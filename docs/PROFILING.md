# Profiling with Tracy

[Tracy](https://github.com/wolfpld/tracy) shows on a timeline what each thread of Kodi does and how long every frame takes. Kodi has markers for it around the main loop, rendering, playback, jobs and JSON-RPC. They are left out of the build unless you ask for them.

## Build Kodi

Get the source code of Tracy:

```
git clone --branch v0.15.1 --depth 1 https://github.com/wolfpld/tracy.git $HOME/tracy
```

Add these options when you configure Kodi:

```
-DCMAKE_BUILD_TYPE=Release -DENABLE_TRACY=ON -DTRACY_SOURCE_DIR=$HOME/tracy
```

Tracy's own options can be added in the same way. These work for WebAssembly on a Samsung TV:

```
-DTRACY_NO_CALLSTACK=ON -DTRACY_NO_SAMPLING=ON -DTRACY_NO_SYSTEM_TRACING=ON -DTRACY_NO_CODE_TRANSFER=ON -DTRACY_NO_BROADCAST=ON -DTRACY_ONLY_IPV4=ON
```

A desktop browser can't be profiled with Tracy, because a web page can't wait for connections. Use the profiler of the browser there.

## Record a trace

Kodi waits for the profiler on TCP port 8086. Start Kodi, then connect with the profiler or with the command line tool. Both have to be the same version as the source code used for Kodi, and are built from its `profiler` and `capture` directories.

```
tracy-capture -a 127.0.0.1 -o kodi.tracy -s 10
```

Kodi can be profiled from another computer too: use its IP address. Anyone who can reach this port can connect, so don't give a build with Tracy to users.

## Add a marker

```cpp
#include "utils/Profiling.h"

void CMyClass::DoSomething()
{
  KODI_PROFILE_ZONE("CMyClass::DoSomething");
```

The zone ends with the scope.
