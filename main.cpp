#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <SDL2/SDL_mixer.h>
#include <filesystem>
#include <string>
#include <iostream>
#include <fstream>
#include <chrono>
#include <ctime>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <thread>
#include <atomic>
#include <mutex>
#include <cmath> // Added for sine waves

extern "C" {
    #include "vendor/theora.h"
}

// ---------- Asset Paths ----------
static const char* FONT_PATH   = "assets/fonts/ai.ttf";
static const char* MUSIC_PATH  = "assets/music.mp3";
static const char* SND_UI_PATH = "assets/UI.wav";
static const char* SND_SELECT_PATH = "assets/select.mp3";
static const char* ATTRACT_DIR = "assets/attract";

// ---------- Colors (Cyberpunk Palette) ----------
const SDL_Color COL_WHITE   = {255, 255, 255, 255};
const SDL_Color COL_BLACK   = {0, 0, 0, 255};
const SDL_Color COL_CYAN    = {0, 255, 255, 255};
const SDL_Color COL_MAGENTA = {255, 0, 255, 255};
const SDL_Color COL_GOLD    = {255, 215, 0, 255};
const SDL_Color COL_RED     = {255, 50, 50, 255};
const SDL_Color COL_DARK    = {20, 20, 25, 240}; // Semi-transparent dark bg

// ---------- Global State ----------
SDL_Texture* gVideoTex = nullptr;
SDL_Renderer* gRenderer = nullptr;
std::thread gVideoThread;
std::atomic<bool> gIsPlaying(false);
std::atomic<bool> gStopVideo(false);
std::mutex gVideoMutex;

theora_t gTheora;
FILE* gTheoraFile = nullptr;

enum class State { Idle, Menu, Timeout };

struct Fonts {
    TTF_Font* large = nullptr;   // ~64
    TTF_Font* medium = nullptr;  // ~48
    TTF_Font* normal = nullptr;  // ~32
    TTF_Font* small = nullptr;   // ~18
} gFonts;

Mix_Music* gMusic = nullptr;
Mix_Chunk* gUISnd = nullptr;
Mix_Chunk* gSelectSnd = nullptr;
pid_t gChildPid = -1;

int gVideoWarmupFrames = 0;

// ---------- Logging ----------
inline void logMsg(const std::string& msg) {
    static std::ofstream log("/tmp/coinclock.log", std::ios::app);
    auto t = std::time(nullptr);
    auto tm = *std::localtime(&t);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    log << "[" << buf << "] " << msg << std::endl;
    log.flush();
}

// ---------- Font / Audio ----------
bool loadFont(TTF_Font*& out, const char* file, int size) {
    out = TTF_OpenFont(file, size);
    if (!out) {
        logMsg(std::string("TTF_OpenFont failed: ") + TTF_GetError());
        return false;
    }
    return true;
}

void playChunk(Mix_Chunk* c, int loops = 0) {
    if (c) Mix_PlayChannel(-1, c, loops);
}

void renderText(SDL_Renderer* r, const std::string& text, int cx, int cy,
                TTF_Font* font, SDL_Color color, bool centered = true) {
    if (text.empty() || !font) return;

    SDL_Surface* surf = TTF_RenderText_Blended(font, text.c_str(), color);
    if (!surf) return;

    SDL_Texture* tex = SDL_CreateTextureFromSurface(r, surf);

    int w = surf->w;
    int h = surf->h;
    int x = centered ? (cx - w / 2) : cx;
    int y = centered ? (cy - h / 2) : cy;

    SDL_Rect dst{ x, y, w, h };

    // Simple drop shadow for better contrast
    SDL_SetTextureColorMod(tex, 0, 0, 0);
    SDL_SetTextureAlphaMod(tex, 100);
    SDL_Rect shadow = dst; shadow.x += 2; shadow.y += 2;
    SDL_RenderCopy(r, tex, nullptr, &shadow);

    // Actual Text
    SDL_SetTextureColorMod(tex, color.r, color.g, color.b);
    SDL_SetTextureAlphaMod(tex, color.a);
    SDL_RenderCopy(r, tex, nullptr, &dst);

    SDL_FreeSurface(surf);
    SDL_DestroyTexture(tex);
}

void drawCard(SDL_Renderer* r, int x, int y, int w, int h, bool selected) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    SDL_Rect rect = { x, y, w, h };

    // 1. Drop Shadow
    SDL_SetRenderDrawColor(r, 0, 0, 0, 150);
    SDL_Rect shad = rect; shad.x += 8; shad.y += 8;
    SDL_RenderFillRect(r, &shad);

    // 2. Background Fill
    if (selected) SDL_SetRenderDrawColor(r, 50, 50, 60, 255);
    else          SDL_SetRenderDrawColor(r, 30, 30, 35, 240);
    SDL_RenderFillRect(r, &rect);

    // 3. Border & Glow
    if (selected) {
        // Outer Glow effect
        SDL_Color c = COL_CYAN;
        for (int i = 1; i <= 4; ++i) {
            SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 150 / i);
            SDL_Rect glow = { x - i, y - i, w + (i * 2), h + (i * 2) };
            SDL_RenderDrawRect(r, &glow);
        }
        // Hard Inner Border
        SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
        SDL_RenderDrawRect(r, &rect);
    } else {
        // Idle Border
        SDL_SetRenderDrawColor(r, 80, 80, 80, 255);
        SDL_RenderDrawRect(r, &rect);
    }

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

// ---------- Music ----------
void startMusicIfIdle() {
    if (gMusic && !Mix_PlayingMusic()) {
        Mix_FadeInMusic(gMusic, -1, 1500);
        logMsg("Music started/resumed.");
    }
}

void stopMusicIfPlaying() {
    if (Mix_PlayingMusic()) {
        Mix_FadeOutMusic(1500);
        logMsg("Music faded out.");
    }
}

// ---------- Process ----------
void terminateChild(pid_t pid, int grace_ms = 2500) {
    if (pid <= 0) return;
    logMsg("Sending SIGTERM to PID " + std::to_string(pid));
    kill(pid, SIGTERM);

    auto start = std::chrono::steady_clock::now();
    int status = 0;
    while (true) {
        pid_t res = waitpid(pid, &status, WNOHANG);
        if (res == pid) {
            gChildPid = -1;
            logMsg("Child exited after SIGTERM.");
            return;
        }
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count() > grace_ms) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    logMsg("Child did not exit in grace period; sending SIGKILL.");
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    gChildPid = -1;
}

bool childExited(pid_t pid) {
    if (pid <= 0) return true;
    int status = 0;
    return waitpid(pid, &status, WNOHANG) == pid;
}

pid_t launchProcess(const char* prog, char* const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        execvp(prog, argv);
        _exit(127);
    }
    return pid;
}

// ---------- Theora Video ----------
std::vector<std::string> getOgvList() {
    std::vector<std::string> videos;
    for (auto& p : std::filesystem::directory_iterator(ATTRACT_DIR)) {
        if (p.path().extension() == ".ogv") {
            videos.push_back(p.path().string());
        }
    }
    return videos;
}

void startIdleVideo(SDL_Renderer* renderer) {
    static int index = 0;
    auto videos = getOgvList();
    if (videos.empty()) {
        logMsg("No attract .ogv videos found.");
        return;
    }

    if (index >= (int)videos.size()) index = 0;
    std::string path = videos[index++];
    logMsg("Starting Theora video: " + path);

    gTheoraFile = fopen(path.c_str(), "rb");
    if (!gTheoraFile) {
        logMsg("Failed to open " + path);
        return;
    }

    memset(&gTheora, 0, sizeof(theora_t));
    theora_start(&gTheora, gTheoraFile);
    if (!gTheora.hasVideo) {
        logMsg("Theora: no video stream in file");
        fclose(gTheoraFile);
        gTheoraFile = nullptr;
        return;
    }

    std::lock_guard<std::mutex> lock(gVideoMutex);
    if (gVideoTex) SDL_DestroyTexture(gVideoTex);
    gVideoTex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_IYUV,
                                  SDL_TEXTUREACCESS_STREAMING,
                                  gTheora.w, gTheora.h);

    gIsPlaying = true;
    gStopVideo = false;
    gVideoWarmupFrames = 10;
}

void stopIdleVideo() {
    if (!gIsPlaying) return;
    gStopVideo = true;
    theora_stop(&gTheora);
    if (gTheoraFile) {
        fclose(gTheoraFile);
        gTheoraFile = nullptr;
    }
    std::lock_guard<std::mutex> lock(gVideoMutex);
    if (gVideoTex) {
        SDL_DestroyTexture(gVideoTex);
        gVideoTex = nullptr;
    }
    gIsPlaying = false;
    logMsg("Stopped Theora video.");
}

void convertMp4ToOgv() {
    using namespace std::filesystem;
    for (auto& p : std::filesystem::directory_iterator(ATTRACT_DIR)) {
        if (p.path().extension() == ".mp4") {
            std::filesystem::path inputPath = p.path();
            std::filesystem::path outputPath = inputPath;
            outputPath.replace_extension(".ogv");

            std::string input = inputPath.string();
            std::string output = outputPath.string();

            logMsg("Converting " + input + " → " + output);

            pid_t pid = fork();
            if (pid == 0) {
                execlp("ffmpeg", "ffmpeg",
                       "-y", "-i", input.c_str(),
                       "-c:v", "libtheora", "-q:v", "7",
                       "-c:a", "libvorbis", "-q:a", "5",
                       output.c_str(),
                       (char*)nullptr);
                _exit(127);
            } else if (pid > 0) {
                int status = 0;
                waitpid(pid, &status, 0);
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    logMsg("Conversion successful: " + output);
                    try { std::filesystem::remove(inputPath); } catch (...) {}
                } else {
                    logMsg("Conversion failed for " + input);
                }
            }
        }
    }
}

// ---------- UI Helpers ----------
void drawPanel(SDL_Renderer* r, int x, int y, int w, int h, Uint8 alpha = 200) {
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    // Background: semi-transparent dark gray
    SDL_SetRenderDrawColor(r, 25, 25, 25, alpha);
    SDL_Rect panel{ x, y, w, h };
    SDL_RenderFillRect(r, &panel);

    // Outer border: soft highlight
    SDL_SetRenderDrawColor(r, 255, 215, 100, 100);
    SDL_RenderDrawRect(r, &panel);

    // Inner border (subtle inset)
    SDL_Rect inner = { x + 3, y + 3, w - 6, h - 6 };
    SDL_SetRenderDrawColor(r, 220, 220, 220, 80);
    SDL_RenderDrawRect(r, &inner);

    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

// ---------- SDL Init / Shutdown ----------
bool initSDL(SDL_Window*& win, SDL_Renderer*& ren) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) != 0) {
        logMsg(std::string("SDL_Init failed: ") + SDL_GetError());
        return false;
    }
    if (TTF_Init() != 0) {
        logMsg(std::string("TTF_Init failed: ") + TTF_GetError());
        SDL_Quit();
        return false;
    }
    if (Mix_OpenAudio(44100, MIX_DEFAULT_FORMAT, 2, 2048) < 0) {
        logMsg(std::string("Mix_OpenAudio failed: ") + Mix_GetError());
        TTF_Quit();
        SDL_Quit();
        return false;
    }

    // Load fonts
    loadFont(gFonts.large,  FONT_PATH, 64);
    loadFont(gFonts.medium, FONT_PATH, 48);
    loadFont(gFonts.normal, FONT_PATH, 32);
    loadFont(gFonts.small,  FONT_PATH, 16);

    // Audio
    gMusic      = Mix_LoadMUS(MUSIC_PATH);
    gUISnd      = Mix_LoadWAV(SND_UI_PATH);
    gSelectSnd  = Mix_LoadWAV(SND_SELECT_PATH);
    startMusicIfIdle();

    win = SDL_CreateWindow("CoinClock",
                           SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                           1920, 1080, SDL_WINDOW_FULLSCREEN);
    if (!win) {
        logMsg(std::string("SDL_CreateWindow failed: ") + SDL_GetError());
        Mix_CloseAudio();
        TTF_Quit();
        SDL_Quit();
        return false;
    }

    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) {
        logMsg(std::string("SDL_CreateRenderer failed: ") + SDL_GetError());
        SDL_DestroyWindow(win);
        Mix_CloseAudio();
        TTF_Quit();
        SDL_Quit();
        return false;
    }

    gRenderer = ren;
    logMsg("Window and renderer created.");
    return true;
}

void shutdownSDL(SDL_Window* win, SDL_Renderer* ren) {
    if (gIsPlaying) {
        stopIdleVideo();
    }

    if (gVideoTex) {
        SDL_DestroyTexture(gVideoTex);
        gVideoTex = nullptr;
    }

    // Free fonts
    if (gFonts.large)  { TTF_CloseFont(gFonts.large);  gFonts.large  = nullptr; }
    if (gFonts.medium) { TTF_CloseFont(gFonts.medium); gFonts.medium = nullptr; }
    if (gFonts.normal) { TTF_CloseFont(gFonts.normal); gFonts.normal = nullptr; }
    if (gFonts.small)  { TTF_CloseFont(gFonts.small);  gFonts.small  = nullptr; }

    // Free audio
    if (gMusic) { Mix_FreeMusic(gMusic); gMusic = nullptr; }
    if (gUISnd) { Mix_FreeChunk(gUISnd); gUISnd = nullptr; }
    if (gSelectSnd) { Mix_FreeChunk(gSelectSnd); gSelectSnd = nullptr; }

    Mix_CloseAudio();

    if (ren) SDL_DestroyRenderer(ren);
    if (win) SDL_DestroyWindow(win);

    gRenderer = nullptr;

    TTF_Quit();
    SDL_Quit();

    logMsg("SDL shutdown complete.");
}

// ---------- ES-DE / Xorg Session ----------
// Run ES-DE via startx for a fixed duration.
// Returns true if it launched; 'timedOut' tells whether we killed it due to time.
bool runTimedEsdeSession(int durationSec, bool& timedOut) {
    timedOut = false;
    if (durationSec <= 0) return false;

    logMsg("Launching ES-DE in DRM/KMS mode for " + std::to_string(durationSec) + " seconds.");

    // Arguments for DRM/KMS
    char* const args[] = {
        (char*)"es-de",
        (char*)"--no-splash",
        nullptr
    };

    gChildPid = launchProcess("es-de", args);
    if (gChildPid <= 0) {
        logMsg("Failed to launch ES-DE.");
        return false;
    }

    auto start = std::chrono::steady_clock::now();

    while (true) {
        int status = 0;
        pid_t res = waitpid(gChildPid, &status, WNOHANG);
        if (res == gChildPid) {
            logMsg("ES-DE exited before timeout.");
            gChildPid = -1;
            break;
        }

        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - start).count();
        if (elapsed >= durationSec) {
            logMsg("Time expired; terminating ES-DE.");
            terminateChild(gChildPid);
            timedOut = true;
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    return true;
}

// ---------- SDL Main Session ----------
// Runs the CoinClock SDL UI once:
// - showTimeoutOnStart: if true, start in Timeout state then return to Idle.
// - outSessionSeconds: set to chosen session duration (0 = none).
// Returns true if user requested to quit the whole app.
bool runCoinClockSDL(int& outSessionSeconds, bool showTimeoutOnStart) {
    outSessionSeconds = 0;

    SDL_Window* win = nullptr;
    SDL_Renderer* ren = nullptr;
    if (!initSDL(win, ren)) {
        logMsg("Failed to initialize SDL; exiting.");
        return true; // fatal
    }

    State state = showTimeoutOnStart ? State::Timeout : State::Idle;

    bool running = true;
    bool quitApp = false;

    SDL_Event ev;
    int menuIndex = 1;
    const int durationsSec[4] = {0, 10, 900, 1800};

    auto lastTick = std::chrono::steady_clock::now();
    auto lastInput = std::chrono::steady_clock::now();
    auto startTime = std::chrono::steady_clock::now();
    const int idleTimeoutSec = 1;

    if (showTimeoutOnStart) {
        lastTick = std::chrono::steady_clock::now();
    }

    logMsg("Entering SDL main loop.");

    while (running) {
        // ---------------- INPUT HANDLING ----------------
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                running = false;
                quitApp = true;
            }

            if (ev.type == SDL_KEYDOWN) {
                lastInput = std::chrono::steady_clock::now();
                if (gIsPlaying) stopIdleVideo();
                const SDL_Keycode k = ev.key.keysym.sym;

                if (k == SDLK_ESCAPE) {
                    running = false;
                    quitApp = true;
                }

                // Idle or Timeout -> Menu
                if ((state == State::Idle || state == State::Timeout) &&
                    (k == SDLK_SPACE || k == SDLK_RETURN || k == SDLK_5)) {
                    playChunk(gUISnd);
                    state = State::Menu;
                }
                // Menu Navigation
                else if (state == State::Menu) {
                    if (k == SDLK_LEFT) {
                        menuIndex = (menuIndex <= 1 ? 3 : menuIndex - 1);
                        playChunk(gUISnd);
                    }
                    if (k == SDLK_RIGHT) {
                        menuIndex = (menuIndex >= 3 ? 1 : menuIndex + 1);
                        playChunk(gUISnd);
                    }
                    if (k == SDLK_RETURN || k == SDLK_SPACE) {
                        playChunk(gSelectSnd);

                        // User has chosen a session time:
                        outSessionSeconds = durationsSec[menuIndex];

                        // Stop music so ES-DE can take over audio
                        stopMusicIfPlaying();

                        // Leave SDL loop so outer code can:
                        // 1. Kill SDL
                        // 2. Launch ES-DE via startx
                        running = false;
                    }
                }
            }
        }

        // Idle video handling
        if (state == State::Idle) {
            auto now = std::chrono::steady_clock::now();
            auto idleTime = std::chrono::duration_cast<std::chrono::seconds>(now - lastInput).count();
            if (idleTime > idleTimeoutSec && !gIsPlaying) {
                startIdleVideo(ren);
            }
            if (gIsPlaying && gTheoraFile && feof(gTheoraFile)) {
                stopIdleVideo();
                startIdleVideo(ren);
            }
        }

        // Timeout state: auto-return to Idle after 5 seconds
        if (state == State::Timeout) {
            auto now = std::chrono::steady_clock::now();
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick).count() > 5000) {
                state = State::Idle;
            }
        }

        // ---------------- RENDER ----------------
        SDL_SetRenderDrawColor(ren, 10, 10, 12, 255); // Deep dark blue/gray background
        SDL_RenderClear(ren);

        // 1. Draw Video Layer
        if (gIsPlaying && gVideoTex) {
            theora_video(&gTheora, gVideoTex);
            if (gVideoWarmupFrames > 0) {
                gVideoWarmupFrames--;
            } else {
                // Full screen video
                SDL_RenderCopy(ren, gVideoTex, nullptr, nullptr);
            }
        }

        // Global animation pulse for text/effects
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startTime).count();
        float pulse = (std::sin(elapsed / 400.0f) + 1.0f) * 0.5f; // 0.0 to 1.0

        int screenW = 1920;
        int screenH = 1080;

        switch (state) {
            case State::Idle: {
                // Overlay darkening so text pops over video
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 100);
                SDL_Rect bottomBar = {0, screenH - 200, screenW, 200};
                SDL_RenderFillRect(ren, &bottomBar);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                // Pulsing "PRESS START" text
                Uint8 alpha = 150 + (Uint8)(pulse * 105);
                SDL_Color pulseCol = {COL_GOLD.r, COL_GOLD.g, COL_GOLD.b, alpha};

                renderText(ren, "PRESS START", screenW / 2, screenH - 140, gFonts.large, pulseCol);
                renderText(ren, "FREE PLAY MODE", screenW / 2, screenH - 60, gFonts.small, COL_CYAN);
                break;
            }

            case State::Menu: {
                // Dim background
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 200);
                SDL_Rect fs = {0, 0, 1920, 1080};
                SDL_RenderFillRect(ren, &fs);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                // Header
                renderText(ren, "SELECT SESSION TIME", screenW / 2, 200, gFonts.large, COL_WHITE);

                // Cards Configuration
                const char* labels[] = {"5 MIN", "15 MIN", "30 MIN"};
                const char* subtext[] = {"QUICK", "STANDARD", "MARATHON"};

                int cardW = 350;
                int cardH = 400;
                int gap = 60;
                int totalW = (cardW * 3) + (gap * 2);
                int startX = (screenW - totalW) / 2;
                int startY = (screenH - cardH) / 2;

                for (int i = 0; i < 3; ++i) {
                    bool isSelected = (menuIndex == (i + 1));
                    int x = startX + i * (cardW + gap);
                    int y = startY;

                    // Pop effect if selected
                    if (isSelected) { y -= 10; }

                    drawCard(ren, x, y, cardW, cardH, isSelected);

                    // Card Text
                    SDL_Color titleCol = isSelected ? COL_CYAN : COL_WHITE;
                    SDL_Color subCol   = isSelected ? COL_GOLD : SDL_Color{150, 150, 150, 255};

                    renderText(ren, labels[i],  x + cardW / 2, y + 120, gFonts.large,  titleCol);
                    renderText(ren, subtext[i], x + cardW / 2, y + 220, gFonts.normal, subCol);

                    if (isSelected) {
                        renderText(ren, "PRESS START", x + cardW / 2, y + 320, gFonts.small, COL_WHITE);
                    }
                }

                // Footer instructions
                renderText(ren,
                           "[ LEFT / RIGHT ] TO SELECT   -   [ START ] TO BEGIN",
                           screenW / 2, screenH - 100, gFonts.small, COL_WHITE);
                break;
            }

            case State::Timeout: {
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(ren, 20, 0, 0, 220); // Red tint overlay
                SDL_Rect fs = {0, 0, 1920, 1080};
                SDL_RenderFillRect(ren, &fs);
                SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_NONE);

                renderText(ren, "TIMES UP!", screenW / 2, screenH / 2 - 50, gFonts.large, COL_RED);
                break;
            }
        }

        SDL_RenderPresent(ren);
        SDL_Delay(16); // ~60 FPS
    }

    shutdownSDL(win, ren);
    return quitApp;
}

// ---------- Main ----------
int main(int, char**) {
    {
        std::ofstream clear("/tmp/coinclock.log", std::ios::trunc);
        clear << "=== CoinClock Log Start ===" << std::endl;
    }

    logMsg("CoinClock starting...");
    //convertMp4ToOgv();

    bool quitAll = false;
    bool showTimeoutOnStart = false;

    while (!quitAll) {
        int sessionSeconds = 0;

        // 1. Boot CoinClock → SDL fullscreen
        bool quitRequested = runCoinClockSDL(sessionSeconds, showTimeoutOnStart);
        showTimeoutOnStart = false; // reset; may be set again after session

        if (quitRequested) {
            quitAll = true;
            break;
        }

        // If no session chosen (e.g. user closed window), exit.
        if (sessionSeconds <= 0) {
            logMsg("No session selected; exiting main loop.");
            quitAll = true;
            break;
        }

        // 2. User chooses a time → Kill SDL (already done) → Launch ES-DE via startx
        bool timedOut = false;
        runTimedEsdeSession(sessionSeconds, timedOut);

        // 3. Time expires → SIGTERM ES-DE → Xorg closes (handled in runTimedEsdeSession)

        // 4. Reinitialize SDL → recreate window → show timeout animation → go idle
        // Next runCoinClockSDL() will start in Timeout state if we timed out.
        showTimeoutOnStart = timedOut;
        // 5. Loop continues; CoinClock idle/menu again
    }

    logMsg("CoinClock shutdown complete.");
    return 0;
}
