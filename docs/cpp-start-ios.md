# Getting started - iOS

This tutorial guides you through the process of integrating the 1DS SDK into your existing C++ iOS app.

## 1. Clone the repository

Run `git clone https://github.com/microsoft/cpp_client_telemetry.git` to clone the repo. If your project requires any of the private modules (ECS, DefaultDataViewer, etc.), you need to fetch the private `lib/modules` submodule. The `lib/modules` submodule is skipped by default (`update = none` in `.gitmodules`); after cloning, run `git submodule update --init --checkout lib/modules` from the repo root to fetch it. You will be prompted to enter your credentials to clone. Use your MSFT GitHub username and GitHub token.

## 2. Build all

### Simulator

Run `build-ios.sh [clean] [release|debug]` script in the root folder of the source tree. This will fetch the necessary build tools and build the SDK. You will be prompted to enter your root password in order to install the necessary build tools and the resulting SDK package.

### Device

Run `build-ios.sh [clean] [release|debug] [arm64|arm64e]`.

### Run iOS tests

Run `./build-tests-ios.sh [release|debug] "<simulator name>"`.

The script requires `python3` on `PATH` to parse `simctl --json` when resolving the simulator name.
GoogleTest archives are written inside the CMake build directory, so separate
macOS and simulator build directories do not overwrite each other's libraries.
The checked-in Xcode test projects consume the default `out/` build directory.

Example:

```sh
./build-tests-ios.sh release "iPhone 17"
```

Use a simulator name returned by `xcrun simctl list devices available`.
The script resolves an exact device name from `simctl --json`, prefers the
newest installed iOS runtime for that device name, and fails if that newest
runtime still contains multiple matches.

If Xcode reports that the requested simulator runtime is missing, install it
from Xcode > Settings > Components or run
`xcodebuild -downloadPlatform iOS -architectureVariant arm64`.

For direct CMake integration, use the standard Apple variables rather than
SDK-specific architecture flags:

```sh
cmake -S . -B out \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT=iphonesimulator \
  -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DCMAKE_BUILD_TYPE=Release \
  -DMATSDK_BUILD_UNIT_TESTS=OFF \
  -DMATSDK_BUILD_FUNC_TESTS=OFF \
  -DMATSDK_BUILD_OBJC_WRAPPER=OFF \
  -DMATSDK_BUILD_SWIFT_WRAPPER=OFF
```

Use `iphoneos` for a device build. Legacy `IOS_ARCH`/`IOS_PLAT` inputs remain
accepted temporarily, but new integrations should use `CMAKE_OSX_*`.

## 3. Integrate the SDK into your C++ project

SDK package contains headers and library installed at the following locations
by default:

* Headers: /usr/local/include/mat
* Library: /usr/local/lib/libmat.a

If you set a custom install prefix via
`CMAKE_OPTS="-DCMAKE_INSTALL_PREFIX=/path/to/install"`, the SDK is installed
under `<prefix>/include/mat` and `<prefix>/lib/libmat.a`.

1DS SDK is built using cmake, but you can explore building it with any other build system of your choice.

## 4. Instrument your code to send a telemetry event

### 1. Include the main 1DS SDK header file in your main.cpp by adding the following statement to the top of your app's implementation file

```cpp
#include "LogManager.hpp"
```

### 2. Use namespace by adding the following statement after your include statements at the top of your app's implementation file

```cpp
using namespace Microsoft::Applications::Events;
```

### 3. Create the default LogManager instance for your project using the following macro in your main file

```cpp
LOGMANAGER_INSTANCE
```

### 4. Initialize the SDK, create and send a telemetry event, and then flush the event queue and shut down the telemetry

logging system by adding the following statements to your main() function.

```cpp
ILogger* logger = LogManager::Initialize("0123456789abcdef0123456789abcdef-01234567-0123-0123-0123-0123456789ab-0123");
logger->LogEvent("My Telemetry Event");
//...
LogManager::FlushAndTeardown();
```

You're done! You can now compile and run your app, and it will send a telemetry event using your ingestion key to your tenant.

Please refer to [EventSender](../examples/cpp/EventSender) sample for more details. Other sample apps can be found [here](../examples/cpp/). All of our SDK samples require CMake build system, but you may consume the SDK using any other alternate build system of your choice (GNU Make, gn, etc.).
