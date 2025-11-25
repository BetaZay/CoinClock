#!/bin/bash
set -e

# --- Config ---
TARGET_NAME="CoinClock"

# --- Default values ---
BUILD_DIR="build-debug"
BUILD_TYPE="Debug"
FRESH_BUILD="false"
RUN_BUILD="false"

# --- Functions ---
usage() {
  echo "Usage: $0 [-d] [-r] [-f] [-h]"
  echo "  -d  Debug Build (default)"
  echo "  -r  Release Build"
  echo "  -f  Fresh build: remove existing build directory"
  echo "  -e  Run the compiled executable"
  echo "  -h  Display this help message."
  exit 1
}

# --- Argument parsing ---
while getopts "drfeh" opt; do
  case "$opt" in
    d) BUILD_DIR="build-debug" BUILD_TYPE="Debug" ;;
    r) BUILD_DIR="build-release" BUILD_TYPE="Release" ;;
    f) FRESH_BUILD="true" ;;
    e) RUN_BUILD="true" ;;
    h) usage ;;
    *) usage ;;
  esac
done

# --- Script Logic ---

echo "--- Building with configuration: $BUILD_TYPE ---"
echo "  Build directory: $BUILD_DIR"

# Handle the -f (fresh) flag
if [ "$FRESH_BUILD" = "true" ]; then
  echo "Performing fresh build: Removing existing directory..."
  rm -rf "$BUILD_DIR"
fi

# Create the build directory if it doesn't exist
if [ ! -d "$BUILD_DIR" ]; then
    echo "Creating build directory: $BUILD_DIR"
    mkdir "$BUILD_DIR"
fi

# Navigate into the build directory
cd "$BUILD_DIR"

# Configure the project with CMake
echo "Configuring CMake project..."
cmake .. -DCMAKE_BUILD_TYPE="$BUILD_TYPE"

# Build the project
echo "Building project..."
cmake --build . --parallel

echo "Copying Font"
cp -r ../assets .

# Run the project if the -e flag is present
if [ "$RUN_BUILD" = "true" ]; then
  echo "Running executable..."
  # Check if the target executable exists
  if [ -x "$TARGET_NAME" ]; then
    ./"$TARGET_NAME"
  else
    echo "Executable '$TARGET_NAME' not found in '$BUILD_DIR'."
    exit 1
  fi
fi

# Return to the original directory
cd ..
