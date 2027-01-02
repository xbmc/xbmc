AC_PREREQ(2.59)
AC_INIT([xbmc-depends], [2.00], [https://github.com/xbmc/xbmc])
: ${CFLAGS=""}
AC_CONFIG_AUX_DIR([build-aux])
# Only touch Makefile.include's mtime if its content actually changed, since every
# dependency's rebuild stamp depends on it and an unconditional rewrite here would
# force a full rebuild of all dependencies on every ./configure run.
AC_CONFIG_FILES([native/config.site.native
                 Makefile.include.tmp:Makefile.include.in
                 target/config.site target/config-binaddons.site
                 target/Toolchain.cmake target/Toolchain_binaddons.cmake
                 native/Toolchain-Native.cmake])
AC_CONFIG_COMMANDS([Makefile.include],
  [if test -f Makefile.include && cmp -s Makefile.include.tmp Makefile.include; then
     rm -f Makefile.include.tmp
   else
     mv -f Makefile.include.tmp Makefile.include
   fi])
AC_CANONICAL_HOST
AC_CANONICAL_BUILD

m4_include([m4/xbmc_arch.m4])
m4_include([m4/ax_cxx_compile_stdcxx.m4])
m4_include([m4/ax_compare_version.m4])

# check for not same cpu value
AC_DEFUN([MC_CHECK_NOT_CPU],
[
  AC_MSG_CHECKING([for $2])
  case $1 in
    $2*)
      AC_MSG_ERROR(error in configure of --with-cpu=$1)
      ;;
    *)
      AC_MSG_RESULT([$1 is not $2])
  esac
])

AC_ARG_ENABLE([debug],
  [AS_HELP_STRING([--enable-debug],
  [enable debugging information (default is yes)])],
  [use_debug=$enableval],
  [use_debug=yes])

AC_ARG_ENABLE([ccache],
  [AS_HELP_STRING([--disable-ccache],
  [disable ccache])],
  [use_ccache=$enableval],
  [use_ccache=yes])

AC_ARG_WITH([linker],
  [AS_HELP_STRING([--with-linker],
  [specify linker to use.])],
  [use_linker=$withval
   use_linker_explicit=yes],
  [use_linker_explicit=no])

AC_ARG_WITH([toolchain],
  [AS_HELP_STRING([--with-toolchain],
  [specify path to toolchain. Auto set for android. Defaults to xcode root for darwin, /usr for linux])],
  [use_toolchain=$withval])

AC_ARG_WITH([platform],
  [AS_HELP_STRING([--with-platform],
  [target platform [auto]])],
  [use_platform=$withval],
  [use_platform=auto])

AC_ARG_WITH([tarballs],
  [AS_HELP_STRING([--with-tarballs],
  [path where tarballs will be saved [prefix/xbmc-tarballs]])],
  [use_tarballs=$withval])

AC_ARG_WITH([cpu],
  [AS_HELP_STRING([--with-cpu],
  [optional. specify target cpu. guessed if not specified])],
  [use_cpu=$withval],
  [use_cpu=auto])

AC_ARG_WITH([sdk-path],
  [AS_HELP_STRING([--with-sdk-path],
  [specify path to sdk (required for android only)])],
  [use_sdk_path=$withval])

AC_ARG_WITH([ndk-path],
  [AS_HELP_STRING([--with-ndk-path],
  [specify path to ndk (optional for android), default is sdk_path/ndk/28.2.13676358])],
  [use_ndk_path=$withval],
  [use_ndk_path=$use_sdk_path/ndk/28.2.13676358])

AC_ARG_WITH([sdk],
  [AS_HELP_STRING([--with-sdk],
  [specify sdk platform version.])],
  [use_sdk=$withval])

AC_ARG_WITH([ndk-api],
  [AS_HELP_STRING([--with-ndk-api],
  [specify ndk level (optional for android), default is 24.])],
  [use_ndk_api=$withval],
  [use_ndk_api=24])

AC_ARG_WITH([rendersystem],
  [AS_HELP_STRING([--with-rendersystem],
  [render system to use])],
  [app_rendersystem=$withval])

AC_ARG_WITH([target-platform],
  [AS_HELP_STRING([--with-target-platform],
  [windowing platforms to build the dependencies for (linux), e.g. "wayland gbm" [host default]])],
  [use_target_platform=$withval])

AC_ARG_WITH([target-cflags],
  [AS_HELP_STRING([--with-target-cflags],
  [C compiler flags (target)])],
  [target_cflags=$withval])

AC_ARG_WITH([target-cxxflags],
  [AS_HELP_STRING([--with-target-cxxflags],
  [C++ compiler flags (target)])],
  [target_cxxflags=$withval],
  [target_cxxflags=$target_cflags])

AC_ARG_WITH([target-ldflags],
  [AS_HELP_STRING([--with-target-ldflags],
  [linker flags. Use e.g. for -l<lib> (target)])],
  [target_ldflags=$withval])

AC_ARG_WITH([ffmpeg-options],
  [AS_HELP_STRING([--with-ffmpeg-options],
  [FFmpeg configure options, e.g. --enable-vaapi (target)])],
  [ffmpeg_options=$withval],
  [ffmpeg_options=default])

if test "$use_ccache" = "yes"; then
  AC_CHECK_PROG(HAVE_CCACHE,ccache,"yes","no",)
  if test "x$HAVE_CCACHE" = "xno" ; then
    use_ccache=no
  fi
fi

AC_PATH_PROG(CURL,curl,"no")
if test "x$CURL" = "xno" ; then
  AC_MSG_ERROR("Missing program: curl")
fi

AC_PATH_PROG(TAR,tar,"no")
if test "x$TAR" = "xno" ; then
  AC_MSG_ERROR("Missing program: tar")
fi

if test "x$use_linker" = "x" ; then
  use_linker=ld
fi

if test "$use_debug" = "yes"; then
  build_type="debug"
else
  build_type="release"
fi

use_host=$host_alias
use_build=$build_cpu-$build_vendor-$build_os
use_buildcpu=$build_cpu

if test "x$host" = "x$build"; then
  use_host=$build_cpu-$build_os
fi

deps_dir=$use_host-$build_type
tool_dir=$build_cpu-$build_os-native
cross_compiling="yes"

case $build in
  aarch64*-*-linux-gnu*|aarch64*-*-linux-uclibc*)
    build_os="linux"
  ;;
  arm*-*-linux-gnu*|arm*-*-linux-uclibc*)
    build_os="linux"
  ;;
  *i686*-linux-gnu*|i*86*-*-linux-uclibc*)
    build_os="linux"
  ;;
  x86_64*-linux-gnu*|x86_64-*-linux-uclibc*)
    build_os="linux"
    android_toolchain_name="linux-x86_64"
  ;;
  *darwin*)
    build_os="osx"
    if test "x$build_cpu" = "xx86_64"; then
      host_includes="-arch x86_64 -mmacosx-version-min=10.15"
    else
      host_includes="-arch arm64 -mmacosx-version-min=11.0"
    fi
    use_xcrun=xcrun

    # acquire build platform (native) sdk sysroot.
    build_platform=macosx
    native_sdk_path=[`$use_xcrun --sdk macosx --show-sdk-path`]
    host_sysroot="$native_sdk_path"
    host_includes="${host_includes} -isysroot $native_sdk_path"

    # We only set CC_FOR_BUILD as we require use_build_toolchain to be populated
    # All other build apps are detected by AC_PATH_PROG further down
    CC_FOR_BUILD=[`$use_xcrun --find clang`]
    use_build_toolchain=[`$CC_FOR_BUILD --version | grep InstalledDir | awk '{ print $2}'`]

    # Android NDK currently only x86_64 prebuilts - Arctic Fox 2020.3.1
    android_toolchain_name="darwin-x86_64"

    host_cxxflags="-std=c++17"

    if test "x$prefix" = "xNONE"; then
      prefix=/Users/Shared/xbmc-depends
    fi
  ;;
  *)
    AC_MSG_ERROR(unsupported native build platform: $build)
esac


if test "x$build_os" = "xosx"; then
  AC_PATH_PROG(SHASUM,shasum,"no")
  if test "x$SHASUM" = "xno" ; then
    AC_MSG_ERROR("Missing program: shasum")
  fi
else
  AC_PATH_PROG(SHA512SUM,sha512sum,"no")
  if test "x$SHA512SUM" = "xno" ; then
    AC_MSG_ERROR("Missing program: sha512sum")
  fi
fi

if test -n $use_build_toolchain; then
  PATH_FOR_BUILD=$use_build_toolchain:$use_build_toolchain/usr/bin:$use_toolchain/bin:$PATH
else
  PATH_FOR_BUILD=$PATH
fi

AC_PATH_PROG([RANLIB_FOR_BUILD], [ranlib], ranlib, $PATH_FOR_BUILD)
AC_PATH_PROG([LD_FOR_BUILD], [ld], ld, $PATH_FOR_BUILD)
AC_PATH_PROG([AR_FOR_BUILD], [ar], ar, $PATH_FOR_BUILD)
AC_PATH_PROG([READELF_FOR_BUILD], [readelf],, $PATH_FOR_BUILD)
AC_PATH_PROG([STRIP_FOR_BUILD], [strip], strip, $PATH_FOR_BUILD)
AC_PATH_PROG([AS_FOR_BUILD], [as], as, $PATH_FOR_BUILD)
AC_PATH_PROG([NM_FOR_BUILD], [nm], nm, $PATH_FOR_BUILD)
AC_PATH_PROG([OBJDUMP_FOR_BUILD], [objdump], objdump, $PATH_FOR_BUILD)
AC_PATH_PROG([CC_FOR_BUILD],[clang gcc llvm-gcc], gcc, $PATH_FOR_BUILD)
AC_PATH_PROG([CXX_FOR_BUILD],[clang++ g++ llvm-g++], g++, $PATH_FOR_BUILD)

platform_cc=gcc
platform_cxx=g++

case $host in
  *-*linux-android*)
    use_toolchain="${use_toolchain:-$use_ndk_path/toolchains/llvm/prebuilt/$android_toolchain_name}"
    platform_cc=$use_host$use_ndk_api-clang
    platform_cxx=$use_host$use_ndk_api-clang++

    platform_tool_prefix=llvm-

    case $host in
      arm*-*linux-android*)
        platform_cc=armv7a-linux-androideabi$use_ndk_api-clang
        platform_cxx=armv7a-linux-androideabi$use_ndk_api-clang++
    esac
  ;;
  wasm32*-unknown-emscripten*)
    platform_cc=emcc
    platform_cxx=em++
    platform_tool_prefix=em
    if test -z "$use_toolchain"; then
      use_toolchain=`dirname \`which emcc\``
    fi
    # Resolve official Emscripten root from em-config (required).
    em_config_bin="$use_toolchain/em-config"
    if test ! -x "$em_config_bin"; then
      alt_em_config_bin="$use_toolchain/upstream/emscripten/em-config"
      if test -x "$alt_em_config_bin"; then
        em_config_bin="$alt_em_config_bin"
      else
        AC_MSG_ERROR([Missing required em-config at $em_config_bin or $alt_em_config_bin])
      fi
    fi
    emscripten_toolchain_root=`"$em_config_bin" EMSCRIPTEN_ROOT 2>/dev/null`
    if test -z "$emscripten_toolchain_root"; then
      AC_MSG_ERROR([em-config EMSCRIPTEN_ROOT returned empty result])
    fi
    use_toolchain="$emscripten_toolchain_root"
    if test ! -f "$use_toolchain/cmake/Modules/Platform/Emscripten.cmake"; then
      AC_MSG_ERROR([Could not find Platform/Emscripten.cmake under EMSCRIPTEN_ROOT: $use_toolchain])
    fi
    platform_additional_path=`"$em_config_bin" LLVM_ROOT 2>/dev/null`
    if test -z "$platform_additional_path"; then
      AC_MSG_ERROR([em-config LLVM_ROOT returned empty result])
    fi
    if test "$use_linker_explicit" != "yes"; then
      use_linker=wasm-ld
    fi
  ;;
  arm-webos-linux-gnueabi|arm-starfish-linux-gnueabi)
    lto_wrap_prefix=gcc-
  ;;
  *darwin*)
    # Again we set CC to find toolchain path for use in AC_PATH_TOOL macros further down
    CC=[`$use_xcrun --find clang`]
    # May as well just set CXX direct as platform_cxx default is g++. Setting the variable
    # before AC_PATH_TOOL causes that macro to do nothing and just use the set variable
    CXX=[`$use_xcrun --find clang++`]
    use_toolchain=[`$CC --version | grep InstalledDir | awk '{ print $2}'`]
esac

if test -n $use_toolchain; then
  PATH_FOR_HOST=$use_toolchain:$use_toolchain/usr/bin:$use_toolchain/bin:$PATH
  if test -n "$platform_additional_path"; then
    PATH_FOR_HOST=$platform_additional_path:$PATH_FOR_HOST
  fi
else
  PATH_FOR_HOST=$PATH
fi

AC_PATH_TOOL([RANLIB], [${platform_tool_prefix}${lto_wrap_prefix}ranlib],, $PATH_FOR_HOST)
AC_PATH_TOOL([LD], [${use_linker}],, $PATH_FOR_HOST)
AC_PATH_TOOL([AR], [${platform_tool_prefix}${lto_wrap_prefix}ar],, $PATH_FOR_HOST)
AC_PATH_TOOL([READELF], [${platform_tool_prefix}readelf],, $PATH_FOR_HOST)
AC_PATH_TOOL([STRIP], [${platform_tool_prefix}strip],, $PATH_FOR_HOST)
AC_PATH_TOOL([AS], [${platform_tool_prefix}as],, $PATH_FOR_HOST)
AC_PATH_TOOL([NM], [${platform_tool_prefix}${lto_wrap_prefix}nm],, $PATH_FOR_HOST)
AC_PATH_TOOL([OBJDUMP], [${platform_tool_prefix}objdump],, $PATH_FOR_HOST)
AC_PATH_TOOL([CC],[$platform_cc],,$PATH_FOR_HOST)
AC_PATH_TOOL([CXX],[$platform_cxx],,$PATH_FOR_HOST)
AC_PATH_PROG([EMCONFIG], [em-config], , $PATH_FOR_HOST)

if test "x$LD" = "x"; then
  AC_MSG_ERROR(No linker found with name ${use_linker}. You may want to provide using --with-linker=<linker>)
fi

case $host in
  *darwin*)
    # MacOS 11 requires explicit isysroot for autoconf compiler tests
    # However we do not want to pollute CFLAGS/CXXFLAGS once compiler tests are complete
    CFLAGS="${CFLAGS} $host_includes"
    CXXFLAGS="${CXXFLAGS} $host_includes"
esac

AC_PROG_CPP

case $host in
  *darwin*)
    CFLAGS=$(echo "$CFLAGS" | sed "s|$host_includes||")
    CXXFLAGS=$(echo "$CXXFLAGS" | sed "s|$host_includes||")
esac

case $host in
  *-*linux-android*)
    deps_dir="$use_host-$use_ndk_api-$build_type"
    platform_cppflags="-DANDROID -DPIC -D_LARGEFILE_SOURCE -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64"
    platform_cflags="-fexceptions -funwind-tables -fstack-protector-strong -no-canonical-prefixes -fPIC"
    optimize_flags="-Os"
    platform_ldflags="-Wl,--exclude-libs,libgcc.a -Wl,--exclude-libs,libatomic.a -L$prefix/$deps_dir/lib/android-$use_ndk_api"

    case $host in
      arm*-*linux-android*)
        if test "x$use_cpu" = "xauto"; then
          use_cpu="armeabi-v7a"
        fi
        if test "x$use_cpu" = "xarmeabi-v7a"; then
          platform_cflags="${platform_cflags} -mtune=cortex-a9 -mfloat-abi=softfp"
        fi
        platform_ldflags="${platform_ldflags} -Wl,--exclude-libs,libunwind.a"
        meson_cpu="arm"
      ;;
      aarch64*-*linux-android*)
        if test "x$use_cpu" = "xauto"; then
          use_cpu="arm64-v8a"
        fi
        if test "x$use_cpu" = "xarm64-v8a"; then
          platform_cflags="${platform_cflags} -mtune=cortex-a53"
        fi
        platform_ldflags="${platform_ldflags} -Wl,-z,max-page-size=16384"
        meson_cpu="aarch64"
      ;;
      i*86*-linux-android*)
        if test "x$use_cpu" = "xauto"; then
          use_cpu=$host_cpu
        fi
        platform_asflags="-DPIC"
        meson_cpu="x86"
      ;;
      x86_64*-linux-android*)
        if test "x$use_cpu" = "xauto"; then
          use_cpu=$host_cpu
        fi
        platform_asflags="-DPIC"
        meson_cpu="x86_64"
      ;;
      *)
        AC_MSG_ERROR(unsupported host ($use_host))
      esac

    platform_cxxflags="$platform_cflags -frtti"
    platform_includes="-isystem $prefix/$deps_dir/include/android-$use_ndk_api"
    platform_os="android"
    meson_system="android"
    #android builds are always cross
    cross_compiling="yes"
  ;;
  arm-webos-linux-gnueabi|arm-starfish-linux-gnueabi)
    meson_cpu="arm"
    if test "x$use_cpu" = "xauto"; then
      use_cpu="armeabi-v7a"
    fi
    use_toolchain="${use_toolchain:-/usr}"
    platform_cppflags="-DPIC -D_LARGEFILE_SOURCE -D_LARGEFILE64_SOURCE -D_FILE_OFFSET_BITS=64"
    platform_cflags="-fPIC -mcpu=cortex-a53 -mtune=cortex-a53 -mfloat-abi=softfp"
    platform_cxxflags="$platform_cflags -static-libstdc++"
    optimize_flags="-Os"
    platform_ldflags="-Wl,-rpath-link=$prefix/$deps_dir/lib"
    platform_os="linux"
    meson_system="linux"
    target_platform="webos"
    app_rendersystem="gles"
  ;;
  arm*-*-linux-gnu*|arm*-*-linux-uclibc*|aarch64*-*-linux-gnu*|aarch*-*-linux-be*)
    case $host in
      arm*-*-linux-gnu*|arm*-*-linux-uclibc*)
        meson_cpu="arm"
      ;;
      aarch64*-*-linux-gnu*|aarch*-*-linux-be*)
        meson_cpu="aarch64"
      ;;
    esac
    if test "x$use_cpu" = "xauto"; then
      use_cpu=$host_cpu
    fi
    use_toolchain="${use_toolchain:-/usr}"
    platform_cppflags="-DPIC"
    platform_cflags="-fPIC"
    platform_cxxflags="$platform_cflags"
    optimize_flags="-Os"
    platform_ldflags="-Wl,-rpath-link=$prefix/$deps_dir/lib"
    platform_os="linux"
    meson_system="linux"
    target_platform="wayland gbm"
  ;;
  *i686*-linux-gnu*|i*86*-*-linux-uclibc*|x86_64*-linux-gnu*|x86_64-*-linux-uclibc*)
    case $host in
      *i686*-linux-gnu*|i*86*-*-linux-uclibc*)
        meson_cpu="x86"
        ffmpeg_cpu="i686"
      ;;
      x86_64*-linux-gnu*|x86_64-*-linux-uclibc*)
        meson_cpu="x86_64"
        ffmpeg_cpu="x86-64"
      ;;
    esac
    use_cpu=$host_cpu
    use_toolchain="${use_toolchain:-/usr}"
    platform_cppflags="-DPIC"
    platform_cflags="-fPIC"
    optimize_flags="-O2"
    platform_cxxflags="$platform_cflags"
    platform_os="linux"
    meson_system="linux"
    ffmpeg_options_default="--enable-vaapi --enable-vdpau --cpu=$ffmpeg_cpu"
    target_platform="x11 wayland gbm"
  ;;
  wasm32*-unknown-emscripten*)
    if test "x$use_cpu" = "xauto"; then
      use_cpu="wasm32"
    fi
    meson_cpu="wasm32"
    meson_system="emscripten"
    platform_os="wasm"
    target_platform="wasm"
    app_rendersystem="gles"
    #emscripten builds are always cross
    cross_compiling="yes"
    has_zlib=0
    platform_cflags="-fPIC -pthread"
    platform_cxxflags="$platform_cflags"
    optimize_flags="-O2"
    platform_ldflags="-pthread"
    ffmpeg_options_default="--disable-asm --disable-x86asm --disable-inline-asm --disable-programs --enable-cross-compile --target-os=none --arch=wasm32"
  ;;
  *darwin*)
    # darwin builds are always cross
    cross_compiling="yes"

    meson_system="darwin"

    case $use_platform in
      tvos)
        target_platform=appletvos
        platform_os="darwin_embedded"
      ;;
      tvos-simulator)
        target_platform=appletvsimulator
        platform_os="darwin_embedded"
      ;;
      ios)
        target_platform=iphoneos
        platform_os="darwin_embedded"
      ;;
      ios-simulator)
        target_platform=iphonesimulator
        platform_os="darwin_embedded"
      ;;
      macos)
        target_platform=macosx
        platform_os="osx"
      ;;
      *)
        AC_MSG_ERROR(error in configure no platform provided --with-platform)
      ;;
    esac

    found_sdk_version=[`$use_xcrun --sdk $target_platform --show-sdk-version`]
    use_sdk="${use_sdk:-$found_sdk_version}"
    use_sdk_path=$($use_xcrun --sdk $target_platform --show-sdk-path)
    sdk_name=$target_platform$use_sdk

    platform_cflags="-ftree-vectorize -pipe -Wno-trigraphs -fpascal-strings -Wreturn-type -Wunused-variable -fmessage-length=0 -gdwarf-2 -Werror=unguarded-availability-new -Wunsupported-availability-guard"
    optimize_flags="-O3"
    platform_ldflags="-Wl,-search_paths_first -L$use_sdk_path/usr/lib"

    case $host in
      x86_64-apple-darwin)
        MC_CHECK_NOT_CPU([$use_cpu], "arm*")

        # setup which cpu to use
        if test "x$use_cpu" = "xauto"; then
          use_cpu=x86_64
          meson_cpu=$use_cpu
        else
          AC_MSG_ERROR(invalid architecture (--with-cpu=$use_cpu))
        fi

        case $platform_os in
          darwin_embedded)
            target_minver="15.0"
          ;;
          osx)
            target_minver="10.15"
          ;;
          *)
            AC_MSG_ERROR(invalid platform for architecture ($host))
          ;;
        esac
      ;;
      aarch64-apple-darwin*)
        MC_CHECK_NOT_CPU([$use_cpu], "*86")

        case $platform_os in
          darwin_embedded)
            target_minver="15.0"
          ;;
          osx)
            target_minver="11.0"
          ;;
          *)
            AC_MSG_ERROR(invalid platform for architecture ($host))
          ;;
        esac

        # setup which cpu to use
        if test "x$use_cpu" = "xauto"; then
          use_cpu=arm64
          meson_cpu="aarch64"
        else
          AC_MSG_ERROR(invalid architecture (--with-cpu=$use_cpu))
        fi
      ;;
    esac

    AX_COMPARE_VERSION([$use_sdk], [ge], [$target_minver], , AC_MSG_ERROR("invalid SDK version provided (--with-sdk=$use_sdk) less than minimum supported ($target_minver)"))

    platform_min_version="$target_platform-version-min=$target_minver"
    platform_includes="-arch $use_cpu -m$platform_min_version -isysroot $use_sdk_path"

    platform_ldflags="${platform_ldflags} $platform_includes"
    platform_cxxflags="$platform_cflags"

    deps_dir="${sdk_name}_${use_cpu}-target-${build_type}"
  ;;
  *)
    AC_MSG_ERROR(unsupported host ($use_host))
esac

if test -n "$use_target_platform"; then
  if test "$platform_os" != "linux" || test "$target_platform" = "webos"; then
    AC_MSG_ERROR(--with-target-platform is only supported for linux hosts other than webos)
  fi
  for p in $use_target_platform; do
    case $p in
      x11|wayland|gbm)
        ;;
      *)
        AC_MSG_ERROR(unsupported target platform ($p) - must be x11 or wayland or gbm)
    esac
  done
  target_platform=$use_target_platform
fi

case $use_platform in
  ios|ios-simulator|tvos|tvos-simulator|macos)
    ;;
  webos)
    ;;
  wasm)
    ;;
  auto)
    ;;
  *)
    AC_MSG_ERROR(unsupported platform ($use_platform))
esac

XBMC_SETUP_ARCH_DEFINES()

case $build in
  *darwin*)
    if test "$platform_os" != "android" && test "$platform_os" != "wasm"; then
      # MacOS 11 requires explicit isysroot for autoconf link tests
      # However we do not want to pollute LDFLAGS once lib link tests are complete
      LDFLAGS="$platform_includes"
      AC_CHECK_LIB([z], [main], has_zlib=1, AC_MSG_WARN("No zlib support in toolchain. Will build libz."); has_zlib=0)
    fi
esac

# Android NDK < 28 has issues with iconv when built with newer SDK
# unsure why webos requires special handling
if test "$platform_os" = "android" || test "$target_platform" = "webos" || test "$platform_os" = "wasm"; then
  need_libiconv=1
  ac_cv_search_iconv_open=-liconv
else
  AC_SEARCH_LIBS([iconv_open],iconv,, AC_MSG_WARN("No iconv support in toolchain. Will build libiconv."); need_libiconv=1; ac_cv_search_iconv_open=-liconv)
fi

case $build in
  *darwin*)
    if test -n "$platform_includes"; then
      LDFLAGS=$(echo "$LDFLAGS" | sed "s|$platform_includes||")
    fi
esac

if test "$ac_cv_search_iconv_open" != "none required"; then
  link_iconv=$ac_cv_search_iconv_open
fi

if test "x$prefix" = "xNONE"; then
  AC_MSG_ERROR([No prefix path defined. Use for ex: --prefix=/opt/xbmc-depends]);
fi

if test "$use_ccache" = "yes"; then
  AC_PATH_TOOL([CCACHE], [ccache],, $PATH_FOR_HOST)
fi

if test -z $use_tarballs; then
  use_tarballs=$prefix/xbmc-tarballs
fi

if test "$platform_os" = "linux"; then
  if test "$app_rendersystem" != "gl" && test "$app_rendersystem" != "gles"; then
    AC_MSG_ERROR(Rendersystem is required for linux - must be gl or gles)
  fi
fi

if test "$platform_os" = "android"; then
  if test -z $use_ndk_path; then
    AC_MSG_ERROR("NDK path is required for android")
  fi

  if ([! test -f "$use_ndk_path/source.properties"] && [! test -f "$use_ndk_path/RELEASE.TXT"]) ; then
    AC_MSG_ERROR("$use_ndk_path is not an NDK directory")
  fi

  if test -z $use_sdk_path; then
    AC_MSG_ERROR("SDK path is required for android")
  fi

  if [ ! test -f $use_sdk_path/tools/bin/sdkmanager ] && [ ! test -f $use_sdk_path/cmdline-tools/bin/sdkmanager ] && [ ! test -f $use_sdk_path/cmdline-tools/latest/bin/sdkmanager ]; then
    AC_MSG_ERROR(verify sdk path)
  fi

  if [ ! test -f $use_ndk_path/sources/android/native_app_glue/android_native_app_glue.h ]; then
    AC_MSG_ERROR(verify ndk path)
  fi

  use_ndk_version=[`cat $use_ndk_path/source.properties | grep "Pkg.Revision" | cut -d'=' -f2 | awk '{print $1}'`]

  #not all sort versions support -V - probe it...
  SORT_PARAMS=""
  sort -V /dev/null > /dev/null 2>&1 && SORT_PARAMS="-V"
  build_tools_path=$use_sdk_path/tools:$use_sdk_path/platform-tools:$use_sdk_path/build-tools/`ls $use_sdk_path/build-tools | sort $SORT_PARAMS | tail -n 1`
fi

# darwin needs unzip in Codesign.command
if test "$platform_os" = "android" || test "$platform_os" = "osx" || test "$platform_os" = "darwin_embedded"; then
  AC_CHECK_PROG(HAVE_UNZIP,unzip,"yes","no",)
  if test "x$HAVE_UNZIP" = "xno"; then
    AC_MSG_ERROR("Missing program: unzip")
  fi
fi
# darwin needs zip in Codesign.command
# android needs zip in tools/android/packaging/Makefile sharedobb target
if test "$platform_os" = "android" || test "$platform_os" = "osx" || test "$platform_os" = "darwin_embedded"; then
  AC_CHECK_PROG(HAVE_ZIP,zip,"yes","no",)
  if test "x$HAVE_ZIP" = "xno"; then
    AC_MSG_ERROR("Missing program: zip")
  fi
fi

# Some dumb checks to see if paths might be correct.
if [ ! `mkdir -p $prefix/$deps_dir/include` ]; then
  AC_MSG_ERROR(unable to create $prefix/$deps_dir/include. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$deps_dir/lib` ]; then
  AC_MSG_ERROR(unable to create $prefix/$deps_dir/lib. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$deps_dir/share` ]; then
  AC_MSG_ERROR(unable to create $prefix/$deps_dir/share. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$tool_dir/include` ]; then
  AC_MSG_ERROR(unable to create $prefix/$tool_dir/include. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$tool_dir/lib` ]; then
  AC_MSG_ERROR(unable to create $prefix/$tool_dir/lib. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$tool_dir/share` ]; then
  AC_MSG_ERROR(unable to create $prefix/$tool_dir/share. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $prefix/$tool_dir/bin` ]; then
  AC_MSG_ERROR(unable to create $prefix/$tool_dir/share. verify that the path and permissions are correct.)
fi

if [ ! `mkdir -p $use_tarballs` ]; then
  AC_MSG_ERROR(unable to create tarballs dir. verify that the path and permissions are correct.)
fi

# remove unwanted optimization flags
tmp_cflags=$(echo $CFLAGS $platform_cflags | sed 's/-O@<:@123@:>@//g;s/-g //g;s/ \{2,\}/ /g')
tmp_cxxflags=$(echo $CXXFLAGS $platform_cxxflags | sed 's/-O@<:@123@:>@//g;s/-g //g;s/ \{2,\}/ /g')
tmp_cppflags=$(echo $platform_cppflags $CPPFLAGS)

release_cppflags="-DNDEBUG=1"
debug_cppflags="-D_DEBUG"

# newer xcode version accept -Og flag, but debugging doesn't work with it
if test "$platform_os" = "osx" || test "$platform_os" = "darwin_embedded"; then
  debug_cflags="-g"
else
  CFLAGS="$tmp_cflags -Og -g"
  AC_COMPILE_IFELSE(
    [AC_LANG_SOURCE([int foo;])],
    [debug_cflags="-Og -g"],
    [debug_cflags="-g"])
fi

# add user supplied flags to the end, so they override our defaults
platform_cflags_release="$tmp_cflags $optimize_flags $target_cflags"
platform_cxxflags_release="$tmp_cxxflags $optimize_flags $target_cxxflags"
platform_cppflags_release="$tmp_cppflags $release_cppflags"
platform_cflags_debug="$tmp_cflags $debug_cflags $target_cflags"
platform_cxxflags_debug="$tmp_cxxflags $debug_cflags $target_cxxflags"
platform_cppflags_debug="$tmp_cppflags $debug_cppflags"
platform_ldflags="${platform_ldflags} $target_ldflags"

if test "$use_debug" = "yes"; then
  platform_cflags="$platform_cflags_debug"
  platform_cxxflags="$platform_cxxflags_debug"
  platform_cppflags="$platform_cppflags_debug"
else
  platform_cflags="$platform_cflags_release"
  platform_cxxflags="$platform_cxxflags_release"
  platform_cppflags="$platform_cppflags_release"
fi

CXXFLAGS="$platform_cxxflags $platform_includes"
CXX_CACHED="$CXX"
AX_CXX_COMPILE_STDCXX([23], [noext], [mandatory])
CXX="$CXX_CACHED"

if test "$ffmpeg_options" = "default"; then
  ffmpeg_options="$ffmpeg_options_default"
fi

# Read python major.minor version from native PYTHON-VERSION file
m4_define([NATIVE_PYTHON_FILE_INPUT],m4_quote(m4_include([native/python3/PYTHON3-VERSION])))
m4_define([NATIVE_PYTHON_MAJOR_MINOR],m4_bregexp(NATIVE_PYTHON_FILE_INPUT,[VERSION=\([0-9]+\.[0-9]+\)\.[0-9]+\s*?],[\1]))
native_py_version=m4_defn([NATIVE_PYTHON_MAJOR_MINOR])

# Read python major.minor version from target PYTHON-VERSION file
m4_define([TARGET_PYTHON_FILE_INPUT],m4_quote(m4_include([target/python3/PYTHON3-VERSION])))
m4_define([TARGET_PYTHON_MAJOR_MINOR],m4_bregexp(TARGET_PYTHON_FILE_INPUT,[VERSION=\([0-9]+\.[0-9]+\)\.[0-9]+\s*?],[\1]))
target_py_version=m4_defn([TARGET_PYTHON_MAJOR_MINOR])

if test "$platform_os" = "android"; then
echo -e
  AC_SUBST(use_sdk_path)
  AC_SUBST(use_ndk_path)
  AC_SUBST(use_ndk_version)
  AC_SUBST(use_ndk_api)
  AC_SUBST(build_tools_path)
fi

AC_SUBST(native_py_version)
AC_SUBST(target_py_version)
AC_SUBST(meson_system)
AC_SUBST(meson_cpu)
AC_SUBST(use_debug)
AC_SUBST(use_host)
AC_SUBST(use_build)
AC_SUBST(deps_dir)
AC_SUBST(tool_dir)
AC_SUBST(use_buildcpu)
AC_SUBST(use_cpu)
AC_SUBST(use_toolchain)
AC_SUBST(use_build_toolchain)
AC_SUBST(use_tarballs)
AC_SUBST(target_platform)
AC_SUBST(target_minver)
AC_SUBST(cross_compiling)
AC_SUBST(platform_asflags)
AC_SUBST(platform_cflags)
AC_SUBST(platform_cppflags)
AC_SUBST(platform_cxxflags)
AC_SUBST(platform_cflags_release)
AC_SUBST(platform_cxxflags_release)
AC_SUBST(platform_cppflags_release)
AC_SUBST(platform_cflags_debug)
AC_SUBST(platform_cxxflags_debug)
AC_SUBST(platform_cppflags_debug)
AC_SUBST(platform_ldflags)
AC_SUBST(platform_includes)
AC_SUBST(platform_os)
AC_SUBST(build_os)
AC_SUBST(has_zlib)
AC_SUBST(link_iconv)
AC_SUBST(need_libiconv)
AC_SUBST(use_ccache)
AC_SUBST(host_includes)
AC_SUBST(host_sysroot)
AC_SUBST(host_cxxflags)
AC_SUBST(app_rendersystem)
AC_SUBST(ffmpeg_options)

[
MESON_CC="${CCACHE:+'$CCACHE'}"
for arg in $CC; do
  MESON_CC="${MESON_CC:+${MESON_CC}, }'$arg'"
done
MESON_CC="[$MESON_CC]"

MESON_CXX="${CCACHE:+'$CCACHE'}"
for arg in $CXX; do
  MESON_CXX="${MESON_CXX:+${MESON_CXX}, }'$arg'"
done
MESON_CXX="[$MESON_CXX]"

# Parse and handle CFLAGS
read -r CFLAGS_ARRAY << EOF
$platform_cppflags $platform_cflags $platform_includes -isystem $prefix/$deps_dir/include
EOF

count=1
for flag in $CFLAGS_ARRAY; do
  if test "$flag" != "-g"
  then
    if test "$flag" != "-gdwarf-2"
    then
      MESON_CFLAGS="${MESON_CFLAGS:+${MESON_CFLAGS}, }'$flag'"
      count=$((count + 1))
    fi
  fi
done
if test "$count" -gt "2"
then
  MESON_CFLAGS="[$MESON_CFLAGS]"
fi

# Parse and handle CXXFLAGS
read -r CXXFLAGS_ARRAY << EOF
$platform_cppflags $platform_cxxflags $platform_includes -isystem $prefix/$deps_dir/include
EOF

count=1
for flag in $CXXFLAGS_ARRAY; do
  if test "$flag" != "-g"
  then
    if test "$flag" != "-gdwarf-2"
    then
      MESON_CXXFLAGS="${MESON_CXXFLAGS:+${MESON_CXXFLAGS}, }'$flag'"
      count=$((count + 1))
    fi
  fi
done
if test "$count" -gt "2"
then
  MESON_CXXFLAGS="[$MESON_CXXFLAGS]"
fi

# Parse and handle LDFLAGS
read -r LDFLAGS_ARRAY << EOF
-L$prefix/$deps_dir/lib $platform_ldflags
EOF

count=1
for flag in $LDFLAGS_ARRAY; do
  MESON_LDFLAGS="${MESON_LDFLAGS:+${MESON_LDFLAGS}, }'$flag'"
  count=$((count + 1))
done
if test "$count" -gt "2"
then
  MESON_LDFLAGS="[$MESON_LDFLAGS]"
fi

cat > $prefix/$deps_dir/share/cross-file.meson << EOF
[binaries]
c = $MESON_CC
cpp = $MESON_CXX
ar = '$AR'
strip = '$STRIP'
cmake = '$prefix/$tool_dir/bin/cmake'
pkgconfig = '$prefix/$tool_dir/bin/pkg-config'
pkg-config = '$prefix/$tool_dir/bin/pkg-config'

[host_machine]
system = '$meson_system'
cpu_family = '$meson_cpu'
cpu = '$use_cpu'
endian = 'little'

[properties]
pkg_config_libdir = '$prefix/$deps_dir/lib/pkgconfig'
cmake_toolchain_file = '$prefix/$deps_dir/share/Toolchain.cmake'

[built-in options]
c_args = $MESON_CFLAGS
c_link_args = $MESON_LDFLAGS
cpp_args = $MESON_CXXFLAGS
cpp_link_args = $MESON_LDFLAGS
default_library = 'static'
prefix = '$prefix/$deps_dir'
libdir = 'lib'
bindir = 'bin'
includedir = 'include'
EOF
]

AC_OUTPUT

cp -vf target/config.site $prefix/$deps_dir/share
cp -vf target/config-binaddons.site $prefix/$tool_dir/share
cp -vf target/Toolchain.cmake $prefix/$deps_dir/share
cp -vf target/Toolchain_binaddons.cmake $prefix/$deps_dir/share
cp -vf native/config.site.native $prefix/$tool_dir/share/config.site
cp -vf native/Toolchain-Native.cmake $prefix/$tool_dir/share

print_cfg() {
  label="$1"
  val="$2"
  if test -z "$val"; then
    printf "%s\n" "$label"
  else
    printf "%-20s %s\n" "$label" "$(printf "%s" "$val" | fold -s -w 79 | sed '2,$s/^/                     /')"
  fi
}

print_cfg "#------- configuration -------#"
print_cfg "ccache:" "$use_ccache"
print_cfg "build type:" "$build_type"
print_cfg "build system:" "$use_build"
print_cfg "build cpu:" "$use_buildcpu"
print_cfg "build includes:" "$host_includes"
print_cfg "toolchain:" "$use_toolchain"
print_cfg "cpu:" "$use_cpu"
print_cfg "host:" "$use_host"
print_cfg "CC:" "$CC"
print_cfg "CXX:" "$CXX"
print_cfg "asflags:" "$platform_asflags"
print_cfg "cflags:" "$platform_cflags"
print_cfg "cxxflags:" "$platform_cxxflags"
print_cfg "cppflags:" "$platform_cppflags"
print_cfg "ldflags:" "$platform_ldflags"
print_cfg "target_platform:" "$target_platform"
print_cfg "platform_includes:" "$platform_includes"
print_cfg "ffmpeg options:" "$ffmpeg_options"
print_cfg "prefix:" "$prefix"
print_cfg "depends:" "$prefix/$deps_dir"
if test "$platform_os" = "android"; then
  print_cfg "ndk-api-level:" "$use_ndk_api"
  print_cfg "build-tools:" "$build_tools_path"
fi
if test "$platform_os" = "darwin_embedded"; then
  if test "$use_platform" = "ios"; then
    simulator_sdk_path=[`$use_xcrun --sdk iphonesimulator --show-sdk-path`]
    print_cfg "use simulator:" "$simulator_sdk_path"
  fi
fi
