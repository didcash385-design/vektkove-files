CC = clang
CXX = clang++
CFLAGS = -arch x86_64 -arch arm64 -mmacosx-version-min=11.0 -fobjc-arc -Wall -Wextra -Werror
APP = Vektkove.app/Contents/MacOS/Vektkove
LAUNCHER = VektkoveLauncher.app/Contents/MacOS/VektkoveLauncher

.PHONY: all test portable-test ai-test vkport-emulator emulator-test emulator-integration-test macos-editions macos-editions-test force-macos-cpp
SODIUM = deps/sodium-mac
AI_SRC = portable/vkai.cpp portable/vkjson.cpp portable/vkpy.cpp portable/vklang.cpp
AI_DEPS = portable/vkcompat.h portable/vkai.h portable/vkpy.h portable/vklang.h third_party/cjson/cJSON.h third_party/cjson/cJSON.c third_party/cjson/LICENSE
CRYPTO_SRC = portable/vkcrypto.cpp
CRYPTO_DEPS = portable/vkcrypto.h
NATIVE_SRC = portable/vknative.cpp
NATIVE_DEPS = portable/vknative.h portable/vknative_abi.h
MODULE_SRC = portable/vkmodules.cpp portable/vkblocks.cpp portable/vkcompiler.cpp portable/vkcore.cpp portable/vknumeric.cpp portable/vkclock.cpp portable/vkfile.cpp
MODULE_DEPS = portable/vkmodules.h portable/vkblocks.h portable/vkcompiler.h portable/vkcore.h portable/vkcompat.h portable/vknumeric.h portable/vkopcodes.h portable/vkclock.h portable/vkfile.h
PACKAGE_SRC = portable/vkpackage.cpp
PACKAGE_DEPS = portable/vkpackage.h
PYTHON_SRC = portable/vkpython.cpp
PYTHON_DEPS = portable/vkpython.h portable/python_runtime.py
EMULATOR_SRC = portable/vkemulator.cpp
SDL3_PREFIX ?=
CXXWARN = -Wall -Wextra -Werror -Wno-missing-field-initializers -Wno-missing-braces
CXXFLAGS = -std=c++17 -arch x86_64 -arch arm64 -mmacosx-version-min=11.0 $(CXXWARN) -O1 -pthread -I$(SODIUM)/include -Iportable
CORE_SRC = $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC)
PLAIN_OBJ = $(patsubst portable/%.cpp,build/plain/%.o,$(CORE_SRC) $(EMULATOR_SRC) portable/vkruntime.cpp portable/vkport.cpp)
SDL_OBJ = $(patsubst portable/%.cpp,build/sdl/%.o,$(CORE_SRC) $(EMULATOR_SRC) portable/vkruntime.cpp portable/vkport.cpp)
MAC_SDL_OBJ = $(filter-out build/sdl/vkemulator.o,$(SDL_OBJ))
MAC_OBJ = $(patsubst portable/%.cpp,build/plain/%.o,$(AI_SRC) $(NATIVE_SRC) $(MODULE_SRC))
VK_OBJ = $(patsubst portable/%.cpp,build/plain/%.o,$(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC))
ALL_HEADERS = $(wildcard portable/*.h portable/*.inc third_party/cjson/*.h third_party/cjson/*.c)
EDITIONS_DIR = build/macos-editions
OBJECTIVE_APP = $(EDITIONS_DIR)/Ovektkove.app/Contents
OBJECTIVE_LAUNCHER = $(OBJECTIVE_APP)/Helpers/OvektkoveLauncher.app/Contents
CPP_APP = $(EDITIONS_DIR)/Vektkove.app/Contents
MACOS_SDL_ARCH ?= $(shell uname -m)
MACOS_SDL_MIN_VERSION ?= 13.0

build/plain/%.o: portable/%.cpp $(ALL_HEADERS) Makefile
	@mkdir -p build/plain
	$(CXX) $(CXXFLAGS) -c $< -o $@

build/sdl/%.o: portable/%.cpp $(ALL_HEADERS) Makefile
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	@mkdir -p build/sdl
	$(CXX) $(CXXFLAGS) -O2 -DVK_USE_SDL3 -I$(SDL3_PREFIX)/include -c $< -o $@
all: $(APP) $(LAUNCHER) vk vkport

macos-editions: $(OBJECTIVE_APP)/MacOS/Ovektkove $(CPP_APP)/MacOS/Vektkove

force-macos-cpp:

macos-editions-test: macos-editions
	"$(OBJECTIVE_APP)/MacOS/Ovektkove" --self-test
	"$(OBJECTIVE_LAUNCHER)/MacOS/OvektkoveLauncher" --self-test
	sh portable/macos_editions_test.sh "$(CPP_APP)"

$(OBJECTIVE_LAUNCHER)/MacOS/OvektkoveLauncher: VKEngine.m VKEngine.h Vektkove.m OvektkoveLauncherInfo.plist $(MAC_OBJ) Makefile
	mkdir -p "$(OBJECTIVE_LAUNCHER)/MacOS" "$(OBJECTIVE_LAUNCHER)/Resources"
	cp OvektkoveLauncherInfo.plist "$(OBJECTIVE_LAUNCHER)/Info.plist"
	cp third_party/mini3d/LICENSE "$(OBJECTIVE_LAUNCHER)/Resources/Mini3D-LICENSE.txt"
	cp third_party/cjson/LICENSE "$(OBJECTIVE_LAUNCHER)/Resources/cJSON-LICENSE.txt"
	$(CC) $(CFLAGS) -DVEKTKOVE_LAUNCHER -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(MAC_OBJ) -lc++ -o "$@"

$(OBJECTIVE_APP)/MacOS/Ovektkove: VKEngine.m VKEngine.h Vektkove.m OvektkoveInfo.plist $(MAC_OBJ) $(OBJECTIVE_LAUNCHER)/MacOS/OvektkoveLauncher Makefile
	mkdir -p "$(OBJECTIVE_APP)/MacOS" "$(OBJECTIVE_APP)/Resources"
	cp OvektkoveInfo.plist "$(OBJECTIVE_APP)/Info.plist"
	cp third_party/mini3d/LICENSE "$(OBJECTIVE_APP)/Resources/Mini3D-LICENSE.txt"
	cp third_party/cjson/LICENSE "$(OBJECTIVE_APP)/Resources/cJSON-LICENSE.txt"
	$(CC) $(CFLAGS) -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(MAC_OBJ) -lc++ -o "$@"

$(CPP_APP)/MacOS/Vektkove: portable/vkmacos.cpp portable/vkemulator.cpp portable/VektkoveCppInfo.plist portable/python_runtime.py third_party/libsodium/LICENSE $(MAC_SDL_OBJ) $(SODIUM)/lib/libsodium.a Makefile force-macos-cpp
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	mkdir -p "$(CPP_APP)/MacOS" "$(CPP_APP)/Frameworks" "$(CPP_APP)/Resources"
	cp portable/VektkoveCppInfo.plist "$(CPP_APP)/Info.plist"
	/usr/libexec/PlistBuddy -c "Set :LSMinimumSystemVersion $(MACOS_SDL_MIN_VERSION)" "$(CPP_APP)/Info.plist"
	cp -L "$(SDL3_PREFIX)/lib/libSDL3.0.dylib" "$(CPP_APP)/Frameworks/libSDL3.0.dylib"
	cp "$(SDL3_PREFIX)/share/licenses/SDL3/LICENSE.txt" "$(CPP_APP)/Resources/SDL3-LICENSE.txt"
	cp third_party/cjson/LICENSE "$(CPP_APP)/Resources/cJSON-LICENSE.txt"
	cp third_party/libsodium/LICENSE "$(CPP_APP)/Resources/libsodium-LICENSE.txt"
	cp LICENSE "$(CPP_APP)/Resources/Vektkove-LICENSE.txt"
	cp portable/python_runtime.py "$(CPP_APP)/MacOS/python_runtime.py"
	$(CXX) -std=c++17 -arch $(MACOS_SDL_ARCH) -mmacosx-version-min=$(MACOS_SDL_MIN_VERSION) $(CXXWARN) -O2 -pthread -DVK_USE_SDL3 -Iportable -I"$(SDL3_PREFIX)/include" -c portable/vkemulator.cpp -o "$(EDITIONS_DIR)/vkemulator-macos.o"
	$(CXX) -std=c++17 -arch $(MACOS_SDL_ARCH) -mmacosx-version-min=$(MACOS_SDL_MIN_VERSION) $(CXXWARN) -O2 -pthread $(MAC_SDL_OBJ) "$(EDITIONS_DIR)/vkemulator-macos.o" $(SODIUM)/lib/libsodium.a -L"$(CPP_APP)/Frameworks" -Wl,-rpath,@executable_path/../Frameworks -lSDL3.0 -lm -o "$(CPP_APP)/MacOS/vk"
	$(CXX) -std=c++17 -arch $(MACOS_SDL_ARCH) -mmacosx-version-min=$(MACOS_SDL_MIN_VERSION) $(CXXWARN) -O2 -I"$(SDL3_PREFIX)/include" portable/vkmacos.cpp -L"$(CPP_APP)/Frameworks" -Wl,-rpath,@executable_path/../Frameworks -lSDL3.0 -o "$@"

$(SODIUM)/lib/libsodium.a:
	portable/build-sodium.sh mac

portable-test: vk $(SODIUM)/lib/libsodium.a
	$(CXX) -std=c++17 $(CXXWARN) -O1 -pthread -fsanitize=address,undefined -I$(SODIUM)/include -Iportable portable/vkport.cpp portable/vkruntime.cpp $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -lm -o /tmp/vkport-test
	sh portable/blocks_test.sh /tmp/vkport-test
	node portable/clock_test.mjs ./vk /tmp/vkport-test
	node portable/file_test.mjs ./vk /tmp/vkport-test
	sh portable/emulator_cli_test.sh /tmp/vkport-test
	portable/difftest.sh /tmp/vkport-test
	python3 portable/fuzz.py /tmp/vkport-test 300 7
	python3 portable/chat_test.py /tmp/vkport-test
	node portable/archive_test.mjs /tmp/vkport-test
	node portable/bytecode_encryption_test.mjs ./vk /tmp/vkport-test
	node portable/game_state_test.mjs /tmp/vkport-test
	sh portable/python_transpile_test.sh ./vk /tmp/vkport-test
	python3 portable/python_runtime_test.py /tmp/vkport-test
	python3 portable/extras_install_test.py
	sh portable/language_transpile_test.sh ./vk /tmp/vkport-test
	sh portable/native_call_test.sh ./vk /tmp/vkport-test
	sh portable/package_test.sh ./vk /tmp/vkport-test
	/tmp/vkport-test compile examples/game2d.vk /tmp/vektkove-game2d-portable.vkb
	/tmp/vkport-test compile examples/button_callbacks.vk /tmp/vektkove-button-callbacks-portable.vkb
	/tmp/vkport-test check examples/collections.vk
	/tmp/vkport-test check examples/string_format.vk
	/tmp/vkport-test check examples/scopes.vk
	/tmp/vkport-test compile examples/multi_server.vk /tmp/vektkove-multi-server-portable.vkb
	/tmp/vkport-test compile examples/multi_client.vk /tmp/vektkove-multi-client-portable.vkb
	sh portable/net_test.sh /tmp/vkport-test
	@test "`./vk keywords | wc -l | tr -d ' '`" = "`/tmp/vkport-test keyword-count`"

ai-test: vk vkport
	$(CXX) -std=c++17 $(CXXWARN) -O1 -Iportable -fsanitize=address,undefined $(AI_SRC) portable/ai_test.cpp -o /tmp/vektkove-ai-test
	node portable/ai_integration_test.mjs /tmp/vektkove-ai-test ./vk ./vkport

$(APP): $(LAUNCHER) VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) Vektkove.m third_party/mini3d/mini3d.c third_party/mini3d/LICENSE Info.plist Makefile $(MAC_OBJ)
	mkdir -p Vektkove.app/Contents/MacOS
	mkdir -p Vektkove.app/Contents/Resources
	mkdir -p Vektkove.app/Contents/Helpers
	rm -rf Vektkove.app/Contents/Helpers/VektkoveLauncher.app
	cp -R VektkoveLauncher.app Vektkove.app/Contents/Helpers/VektkoveLauncher.app
	cp Info.plist Vektkove.app/Contents/Info.plist
	cp third_party/mini3d/LICENSE Vektkove.app/Contents/Resources/Mini3D-LICENSE.txt
	cp third_party/cjson/LICENSE Vektkove.app/Contents/Resources/cJSON-LICENSE.txt
	$(CC) $(CFLAGS) -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(MAC_OBJ) -lc++ -o "$@"

$(LAUNCHER): VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) Vektkove.m third_party/mini3d/mini3d.c third_party/mini3d/LICENSE LauncherInfo.plist Makefile $(MAC_OBJ)
	mkdir -p VektkoveLauncher.app/Contents/MacOS
	mkdir -p VektkoveLauncher.app/Contents/Resources
	cp LauncherInfo.plist VektkoveLauncher.app/Contents/Info.plist
	cp third_party/mini3d/LICENSE VektkoveLauncher.app/Contents/Resources/Mini3D-LICENSE.txt
	cp third_party/cjson/LICENSE VektkoveLauncher.app/Contents/Resources/cJSON-LICENSE.txt
	$(CC) $(CFLAGS) -DVEKTKOVE_LAUNCHER -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(MAC_OBJ) -lc++ -o "$@"

vk: VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) vk.m Makefile $(SODIUM)/lib/libsodium.a $(VK_OBJ)
	$(CC) $(CFLAGS) -pthread -I$(SODIUM)/include -framework Foundation VKEngine.m vk.m $(VK_OBJ) $(SODIUM)/lib/libsodium.a -lc++ -o "$@"

vkport: portable/vkport.cpp portable/vkruntime.cpp portable/vkruntime.h portable/vkhelpers.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) $(EMULATOR_SRC) portable/vkemulator.h Makefile $(SODIUM)/lib/libsodium.a $(PLAIN_OBJ)
	$(CXX) $(CXXFLAGS) $(PLAIN_OBJ) $(SODIUM)/lib/libsodium.a -lm -o "$@"

vkport-emulator: portable/vkport.cpp portable/vkruntime.cpp portable/vkruntime.h portable/vkhelpers.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) $(EMULATOR_SRC) portable/vkemulator.h Makefile $(SODIUM)/lib/libsodium.a $(SDL_OBJ)
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CXX) $(CXXFLAGS) $(SDL_OBJ) $(SODIUM)/lib/libsodium.a -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -lm -o "$@"

emulator-test: $(EMULATOR_SRC) portable/vkemulator.h portable/vkemulator_test.cpp
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CXX) -std=c++17 -O2 $(CXXWARN) -Iportable -DVK_USE_SDL3 -I$(SDL3_PREFIX)/include portable/vkemulator.cpp portable/vkemulator_test.cpp -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -o /tmp/vkemulator-test
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy /tmp/vkemulator-test

emulator-integration-test: $(EMULATOR_SRC) portable/vkemulator.h portable/vkruntime.cpp portable/vkruntime.h portable/vkport_emulator_test.cpp portable/triangle.obj $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(SODIUM)/lib/libsodium.a
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CXX) -std=c++17 -O2 $(CXXWARN) -Iportable -DVK_USE_SDL3 -pthread -Ideps/sodium-mac/include -I$(SDL3_PREFIX)/include portable/vkport_emulator_test.cpp portable/vkruntime.cpp $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -lm -o /tmp/vkport-emulator-test
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy /tmp/vkport-emulator-test

engine_test: VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) engine_test.m Makefile $(MAC_OBJ)
	$(CC) $(CFLAGS) -framework Foundation VKEngine.m engine_test.m $(MAC_OBJ) -lc++ -o "$@"

test: all engine_test
	@test "`./vk --version`" = "Vektkove 2.1.1"
	@test "`./vkport --version`" = "Vektkove 2.3.0"
	python3 portable/extras_install_test.py
	node portable/module_import_test.mjs ./vk ./vkport
	sh portable/native_call_test.sh ./vk ./vkport
	@test "`./vk run examples/codecs.vk`" = "`printf 'SGVsbG8sIFZla3Rrb3ZlIQ==\\nHello, Vektkove!\\nHello, Vektkove!\\n'`"
	@test "`./vkport run examples/codecs.vk`" = "`printf 'SGVsbG8sIFZla3Rrb3ZlIQ==\\nHello, Vektkove!\\nHello, Vektkove!\\n'`"
	@test "`./vk run examples/collections.vk`" = "`printf '2\\npotion\\n100\\n1\\n1\\n{\"name\":\"Ada\",\"stats\":{\"health\":100,\"inventory\":[\"potion\",\"shield\"]}}\\n'`"
	@test "`./vkport run examples/collections.vk`" = "`printf '2\\npotion\\n100\\n1\\n1\\n{\"name\":\"Ada\",\"stats\":{\"health\":100,\"inventory\":[\"potion\",\"shield\"]}}\\n'`"
	@test "`./vk run examples/string_format.vk`" = "`printf 'Player: Ada | score=42\\nHello, Ada! Score: 42. {ready}\\n'`"
	@test "`./vkport run examples/string_format.vk`" = "`printf 'Player: Ada | score=42\\nHello, Ada! Score: 42. {ready}\\n'`"
	@test "`./vk run examples/scopes.vk`" = "`printf 'Temporary score: 25\\n10\\n'`"
	@test "`./vkport run examples/scopes.vk`" = "`printf 'Temporary score: 25\\n10\\n'`"
	./vk check examples/collections.vk
	./vkport check examples/collections.vk
	./vk check examples/string_format.vk
	./vkport check examples/string_format.vk
	./vk check examples/scopes.vk
	./vkport check examples/scopes.vk
	./engine_test
	"$(APP)" --self-test
	"$(LAUNCHER)" --self-test
	./vk compile examples/hello.vk /tmp/vektkove-test.vkb
	./vk run /tmp/vektkove-test.vkb
	node portable/bytecode_encryption_test.mjs ./vk ./vkport
	./vk check examples/hello.vk
	./vkport check examples/hello.vk
	./vk check examples/button_callbacks.vk
	./vkport check examples/button_callbacks.vk
	@test "`./vk score examples/hello.vk`" = 1
	@test "`./vkport score LICENSE`" = 0
	./vk compile examples/scene3d.vk /tmp/vektkove-scene3d-test.vkb
	./vk run /tmp/vektkove-scene3d-test.vkb
	./vk compile examples/code3d.vk /tmp/vektkove-code3d-test.vkb
	./vk run /tmp/vektkove-code3d-test.vkb
	./vk compile examples/voxel3d.vk /tmp/vektkove-voxel3d-test.vkb
	./vk run /tmp/vektkove-voxel3d-test.vkb
	./vk compile examples/physics3d.vk /tmp/vektkove-physics3d-test.vkb
	./vk run /tmp/vektkove-physics3d-test.vkb
	./vk compile examples/boxphysics3d.vk /tmp/vektkove-boxphysics3d-test.vkb
	./vk run /tmp/vektkove-boxphysics3d-test.vkb
	./vk compile examples/entity3d.vk /tmp/vektkove-entity3d-test.vkb
	./vk run /tmp/vektkove-entity3d-test.vkb
	./vk check examples/game_state.vk
	./vkport check examples/game_state.vk
	./vk compile examples/game_state.vk /tmp/vektkove-game-state-test.vkb
	./vk compile examples/ai.vk /tmp/vektkove-ai-example.vkb
	./vk compile examples/game2d.vk /tmp/vektkove-game2d-test.vkb
	./vk run /tmp/vektkove-game2d-test.vkb
	./vk compile examples/button_callbacks.vk /tmp/vektkove-button-callbacks-test.vkb
	./vkport compile examples/button_callbacks.vk /tmp/vektkove-button-callbacks-portable-test.vkb
	./vk compile examples/server.vk /tmp/vektkove-server-test.vkb
	./vk compile examples/client.vk /tmp/vektkove-client-test.vkb
	./vk compile examples/multi_server.vk /tmp/vektkove-multi-server-test.vkb
	./vk compile examples/multi_client.vk /tmp/vektkove-multi-client-test.vkb
	./vkport compile examples/game2d.vk /tmp/vektkove-game2d-portable-test.vkb
	./vkport compile examples/physics3d.vk /tmp/vektkove-physics3d-portable-test.vkb
	./vkport compile examples/boxphysics3d.vk /tmp/vektkove-boxphysics3d-portable-test.vkb
	./vkport compile examples/entity3d.vk /tmp/vektkove-entity3d-portable-test.vkb
	./vkport compile examples/game_state.vk /tmp/vektkove-game-state-portable-test.vkb
	./vkport compile examples/multi_server.vk /tmp/vektkove-multi-server-portable-test.vkb
	./vkport compile examples/multi_client.vk /tmp/vektkove-multi-client-portable-test.vkb
	python3 portable/chat_test.py ./vkport
	node portable/archive_test.mjs ./vkport
	node portable/game_state_test.mjs ./vkport
	sh portable/net_test.sh ./vkport
	sh portable/python_transpile_test.sh ./vk ./vkport
	python3 portable/python_runtime_test.py ./vk ./vkport
	sh portable/language_transpile_test.sh ./vk ./vkport
	sh portable/package_test.sh ./vk ./vkport
	@test `./vk keywords | wc -l | tr -d ' '` -eq 1738
	@test "`./vkport keyword-count`" = "`./vk keywords | wc -l | tr -d ' '`"