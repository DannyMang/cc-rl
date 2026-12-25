#!/bin/sh
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
game="${CC_APP:-$HOME/Library/Application Support/Steam/steamapps/common/CastleCrashers/Castle Crashers.app}"
clang -arch x86_64 -O1 -g -fno-inline -Wall -Wno-deprecated-declarations -Wno-unused-parameter \
    -dynamiclib -o "$here/libccshim.dylib" "$here/shim.c" \
    -F "$game/Contents/Frameworks" -framework SDL2 -framework OpenGL \
    -L "$game/Contents/MacOS" -lsteam_api \
    -Wl,-rpath,@executable_path/../Frameworks
install_name_tool -change @loader_path/libsteam_api.dylib @executable_path/libsteam_api.dylib "$here/libccshim.dylib"
echo "built $here/libccshim.dylib"
