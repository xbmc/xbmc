include ../../Makefile.include MARIADB-VERSION ../../download-files.include
DEPS = ../../Makefile.include MARIADB-VERSION Makefile ../../download-files.include \
                                  01-android.patch \
                                  02-linux-pthread.patch \
                                  03-win-uwp.patch \
                                  04-win-installpkgconfig.patch \
                                  05-all-installtargets.patch \
                                  06-emscripten-no-shared.patch \
                                  07-all-fix_zstd_libraries.patch

LIBDYLIB=$(PLATFORM)/build/lib$(LIBNAME)/lib$(LIBNAME)client.a

# build all plugins as static
PLUGIN_BUILD_FLAGS=-DCLIENT_PLUGIN_DIALOG=STATIC
PLUGIN_BUILD_FLAGS+=-DCLIENT_PLUGIN_SHA256_PASSWORD=STATIC -DCLIENT_PLUGIN_CACHING_SHA2_PASSWORD=STATIC
PLUGIN_BUILD_FLAGS+=-DCLIENT_PLUGIN_MYSQL_CLEAR_PASSWORD=STATIC -DCLIENT_PLUGIN_MYSQL_OLD_PASSWORD=STATIC
PLUGIN_BUILD_FLAGS+=-DCLIENT_PLUGIN_CLIENT_ED25519=STATIC -DCLIENT_PLUGIN_ZSTD=STATIC

# tvos: warning: setcontext is not implemented and will always fail
ifeq ($(findstring appletv,$(TARGET_PLATFORM)),appletv)
  PLUGIN_BUILD_FLAGS+=-DHAVE_UCONTEXT_H= -DHAVE_FILE_UCONTEXT_H=
endif

# webos: warning: setcontext is not implemented and will always fail
ifeq ($(TARGET_PLATFORM),webos)
  PLUGIN_BUILD_FLAGS+=-DHAVE_UCONTEXT_H= -DHAVE_FILE_UCONTEXT_H=
endif

# Disable GSSAPI authentication plugin (not widely used by Kodi users)
PLUGIN_BUILD_FLAGS+=-DCLIENT_PLUGIN_AUTH_GSSAPI_CLIENT=OFF

# configuration settings
CMAKE_OPTIONS=-DWITH_SSL=OPENSSL \
              -DWITH_UNIT_TESTS:BOOL=OFF \
              -DWITH_EXTERNAL_ZLIB:BOOL=ON \
              -DWITH_CURL:BOOL=OFF \
              -DZSTD_ROOT_DIR=$(PREFIX) \
              -DCMAKE_COMPILE_WARNING_AS_ERROR=OFF \
              -DINSTALL_STATIC=ON

all: .installed-$(PLATFORM)

.configured-$(PLATFORM): $(DEPS) | $(TARBALLS_LOCATION)/$(ARCHIVE).$(HASH_TYPE)
	rm -rf $(PLATFORM); mkdir -p $(PLATFORM)/build
	cd $(PLATFORM); $(ARCHIVE_TOOL) $(ARCHIVE_TOOL_FLAGS) $(TARBALLS_LOCATION)/$(ARCHIVE)
ifeq ($(OS),android)
	cd $(PLATFORM); patch -p1 -i ../01-android.patch
endif
ifeq ($(OS),linux)
	cd $(PLATFORM); patch -p1 -i ../02-linux-pthread.patch
endif
ifeq ($(OS),windows)
	cd $(PLATFORM); patch -p1 -i ../03-win-uwp.patch
	cd $(PLATFORM); patch -p1 -i ../04-win-installpkgconfig.patch
endif
ifeq ($(OS),wasm)
	cd $(PLATFORM); patch -p1 -i ../06-emscripten-no-shared.patch
endif
	cd $(PLATFORM); patch -p1 -i ../05-all-installtargets.patch
	cd $(PLATFORM); patch -p1 -i ../07-all-fix_zstd_libraries.patch
	cd $(PLATFORM)/build; $(CMAKE) $(PLUGIN_BUILD_FLAGS) $(CMAKE_OPTIONS) ..
	touch $@

$(LIBDYLIB): .configured-$(PLATFORM)
	$(MAKE) -C $(PLATFORM)/build

.installed-$(PLATFORM): $(LIBDYLIB)
	$(MAKE) -C $(PLATFORM)/build install
	rm -f $(PREFIX)/lib/mariadb/*.so $(PREFIX)/lib/mariadb/*.dylib
ifeq ($(OS),wasm)
	# static-only target: pkg-config references -lmariadb but only libmariadbclient.a exists
	cd $(PREFIX)/lib/mariadb && ln -sf libmariadbclient.a libmariadb.a
endif
	touch $@

clean:
	$(MAKE) -C $(PLATFORM) clean
	rm -f .installed-$(PLATFORM) .configured-$(PLATFORM)

distclean::
	rm -rf $(PLATFORM) .installed-$(PLATFORM) .configured-$(PLATFORM)
