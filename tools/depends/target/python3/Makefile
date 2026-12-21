include ../../Makefile.include PYTHON3-VERSION ../../download-files.include
DEPS = ../../Makefile.include Makefile PYTHON3-VERSION ../../download-files.include \
                                 apple.patch \
                                 static-compile.patch \
                                 10-android-modules.patch \
                                 11-android-ctypes.patch \
                                 13-wasm-em-config-clang.patch \
                                 14-wasm-build-wasm-default.patch \
                                 15-wasm-static-hacl.patch \
                                 16-ios-static-nonframework.patch \
                                 19-tvos-host.patch \
                                 21-wasm-em-js-deps.patch \
                                 22-wasm-trampoline-static.patch \
                                 23-wasm-static-linking.patch \
                                 24-wasm-optional-reference-types.patch \
                                 25-socket-netdb-lock.patch

ifeq ($(findstring apple-darwin, $(HOST)), apple-darwin)
  ifeq ($(OS), darwin_embedded)
    EXTRA_CONFIGURE=ac_cv_func_wait3=no ac_cv_func_wait4=no ac_cv_func_waitpid=no \
                    ac_cv_func_execv=no ac_cv_func_fexecv=no ac_cv_func_getentropy=no \
                    ac_cv_func_setpriority=no ac_cv_func_sendfile=no ac_cv_header_sched_h=no \
                    ac_cv_func_posix_spawn=no ac_cv_func_posix_spawnp=no \
                    ac_cv_func_forkpty=no ac_cv_lib_util_forkpty=no \
                    ac_cv_func_getgroups=no \
                    ac_cv_func_system=no \
                    ac_cv_func_dup3=no \
                    ac_cv_func_pipe2=no
    export SDKROOT
  endif
  ifeq ($(OS), osx)
    EXTRA_CONFIGURE+= ac_cv_func_dup3=no ac_cv_func_pipe2=no
    export SDKROOT
  endif
  # required for _localemodule
  EXTRA_CONFIGURE+= ac_cv_lib_intl_textdomain=yes

  # Python already handles older OSs correctly internally
  # config.site appends a CFLAGS given here after the platform's, so it overrides them
  EXTRA_CONFIGURE+= CFLAGS=-Wno-error=unguarded-availability-new
endif

ifeq ($(OS), linux)
  EXTRA_CONFIGURE=ac_cv_pthread=yes
  ifeq ($(TARGET_PLATFORM),webos)
    # Force intl check to succeed
    EXTRA_CONFIGURE+=ac_cv_lib_intl_textdomain=yes
  endif
endif

ifeq ($(OS),wasm)
  # Cross-compiling to wasm cannot run AX_C_FLOAT_WORDS_BIGENDIAN's probe.
  # WebAssembly is little-endian, so preset the cache result. Also disable
  # forkpty: posixmodule builds the forkpty wrapper under HAVE_FORKPTY, but the
  # PyOS_*Fork helpers it calls are only built when HAVE_FORK is available.
  # memfd_create is also misdetected here and fails at link time with emcc.
  EXTRA_CONFIGURE+= ax_cv_c_float_words_bigendian=no \
                    ac_cv_func_forkpty=no ac_cv_lib_util_forkpty=no \
                    ac_cv_func_memfd_create=no

  # libpython is linked statically into the Kodi binary, so there is no dlopen()
  # for extension modules; MODULE_BUILDTYPE=static builds them all into the
  # archive. Saying so keeps configure from picking dynload_shlib.o, whose
  # dlopen() emcc provides but which can never succeed here.
  EXTRA_CONFIGURE+= --disable-wasm-dynamic-linking

  # Unless told which libraries to link, configure uses the Emscripten ports
  # of these, which emcc downloads and builds instead of the depends ones.
  EXTRA_CONFIGURE+= ZLIB_LIBS=-lz BZIP2_LIBS=-lbz2 LIBSQLITE3_LIBS=-lsqlite3

  # WebAssembly's indirect calls check the full signature, so the fpcasts
  # CPython and its modules rely on trap without the call trampoline.
  CFLAGS+= -DPY_CALL_TRAMPOLINE
  # Chromium 85 on Samsung TVs does not support WASM reference types.
  CFLAGS+= -mno-reference-types
  export CFLAGS
endif

# Disabled c extension modules for all platforms
PY_MODULES = py_cv_module_grp=n/a \
             py_cv_module_syslog=n/a \
             py_cv_module__dbm=n/a \
             py_cv_module__gdbm=n/a \
             py_cv_module__uuid=n/a \
             py_cv_module_readline=n/a \
             py_cv_module__curses=n/a \
             py_cv_module__curses_panel=n/a \
             py_cv_module_xxlimited=n/a \
             py_cv_module_xxlimited_35=n/a \
             py_cv_module_xxsubtype=n/a \
             py_cv_module__tkinter=n/a \
             py_cv_module__codecs_jp=n/a \
             py_cv_module__codecs_kr=n/a \
             py_cv_module__codecs_tw=n/a

# These modules use "internal" libs for building. The required static archives
# are not installed outside of the cpython build tree, and cause failure in kodi linking
# If we wish to support them in the future, we should create "system libs" for them
PY_MODULES+= py_cv_module__decimal=n/a \
             py_cv_module__sha2=n/a \
             py_cv_module__zstd=n/a


ifeq ($(OS), darwin_embedded)
  PY_MODULES+= py_cv_module__posixsubprocess=n/a \
               py_cv_module__scproxy=n/a

  # A real iOS/tvOS triplet, not the tree's darwin one: CPython derives
  # ac_sys_system, the deployment target and the simulator split from it.
  ifeq ($(findstring iphone,$(TARGET_PLATFORM)),iphone)
    PYTHON_HOST=$(subst -darwin,-ios$(APPLE_DEPLOYMENT_TARGET),$(HOST))
  else
    PYTHON_HOST=$(subst -darwin,-tvos$(APPLE_DEPLOYMENT_TARGET),$(HOST))
  endif
  ifeq ($(findstring simulator,$(TARGET_PLATFORM)),simulator)
    PYTHON_HOST:=$(PYTHON_HOST)-simulator
  endif
  EXTRA_CONFIGURE+= --host=$(PYTHON_HOST)
endif

# configuration settings
CONFIGURE=./configure --prefix=$(PREFIX) \
                      --disable-shared \
                      --without-ensurepip \
                      --disable-framework \
                      --enable-ipv6 \
                      --with-build-python=$(NATIVEPREFIX)/bin/python3 \
                      --with-system-expat=yes \
                      --disable-test-modules \
                      MODULE_BUILDTYPE=static \
                      $(PY_MODULES) \
                      $(EXTRA_CONFIGURE)

# Use LIBS as some platforms (webos) require iconv to be late on the linker line
# appending to LDFLAGS puts the iconv link argument too early, causing link failures
export LIBS=$(LINK_ICONV)

LIBDYLIB=$(PLATFORM)/libpython$(PYTHON_VERSION).a

all: .installed-$(PLATFORM)

.configured-$(PLATFORM): $(DEPS) | $(TARBALLS_LOCATION)/$(ARCHIVE).$(HASH_TYPE)
	rm -rf $(PLATFORM)/*; mkdir -p $(PLATFORM)
	cd $(PLATFORM); $(ARCHIVE_TOOL) $(ARCHIVE_TOOL_FLAGS) $(TARBALLS_LOCATION)/$(ARCHIVE)
	cd $(PLATFORM); patch -p1 -i ../apple.patch
	cd $(PLATFORM); patch -p1 -i ../static-compile.patch
# Merged upstream (python/cpython#150453, 3.16); drop it once our python includes it.
	cd $(PLATFORM); patch -p1 -i ../25-socket-netdb-lock.patch

ifeq ($(OS),android)
	cd $(PLATFORM); patch -p1 -i ../10-android-modules.patch
	cd $(PLATFORM); patch -p1 -i ../11-android-ctypes.patch
endif
ifeq ($(OS),wasm)
	cd $(PLATFORM); patch -p1 -i ../13-wasm-em-config-clang.patch
	cd $(PLATFORM); patch -p1 -i ../14-wasm-build-wasm-default.patch
	cd $(PLATFORM); patch -p1 -i ../15-wasm-static-hacl.patch
# Merged upstream: python/cpython#156798 and #157238 (3.16).
	cd $(PLATFORM); patch -p1 -i ../21-wasm-em-js-deps.patch
	cd $(PLATFORM); patch -p1 -i ../22-wasm-trampoline-static.patch
# Pending upstream review (python/cpython#156781).
	cd $(PLATFORM); patch -p1 -i ../23-wasm-static-linking.patch
	cd $(PLATFORM); patch -p1 -i ../24-wasm-optional-reference-types.patch
endif
ifeq ($(findstring iphone,$(TARGET_PLATFORM)),iphone)
# Merged upstream (python/cpython#156110); drop it when we bump python past 3.16.
	cd $(PLATFORM); patch -p1 -i ../16-ios-static-nonframework.patch
endif
ifeq ($(findstring appletv,$(TARGET_PLATFORM)),appletv)
# Subset of python/cpython#159944 (3.16); drop it when we bump python past 3.16.
	cd $(PLATFORM); patch -p1 -i ../19-tvos-host.patch
endif
	cd $(PLATFORM); $(AUTORECONF)
	cd $(PLATFORM); $(CONFIGURE)
	touch $@

$(LIBDYLIB): .configured-$(PLATFORM)
	$(MAKE) -C $(PLATFORM) libpython$(PYTHON_VERSION).a
	touch $@

.installed-$(PLATFORM): $(LIBDYLIB)
# We specifically use -j1 as some threading issues can occur with install directory creation
	$(MAKE) -C $(PLATFORM) install -j1
	find $(PREFIX)/lib/python$(PYTHON_VERSION) -type f -name "*.pyc" -delete
	find $(PREFIX)/lib/python$(PYTHON_VERSION) -type d -name "config-$(PYTHON_VERSION)-*" -exec rm -r {} +
# pip's installer, venv and the Tk tools cannot be used with the embedded interpreter
	cd $(PREFIX)/lib/python$(PYTHON_VERSION); rm -rf ensurepip idlelib tkinter turtle.py turtledemo venv
	touch $(LIBDYLIB)
	touch $@

clean:
	rm -rf .installed-$(PLATFORM) .configured-$(PLATFORM)

distclean::
	rm -rf $(PLATFORM) .installed-$(PLATFORM) .configured-$(PLATFORM)
