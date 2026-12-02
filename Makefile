CC = clang
CFLAGS = -arch x86_64 -arch arm64 -mmacosx-version-min=11.0 -fobjc-arc -Wall -Wextra -Werror
APP = Vektkove.app/Contents/MacOS/Vektkove
LAUNCHER = VektkoveLauncher.app/Contents/MacOS/VektkoveLauncher

.PHONY: all test portable-test ai-test vkport-emulator emulator-test emulator-integration-test
SODIUM = deps/sodium-mac
AI_SRC = portable/vkai.c portable/vkjson.c portable/vkpy.c portable/vklang.c
AI_DEPS = portable/vkai.h portable/vkpy.h portable/vklang.h third_party/cjson/cJSON.h third_party/cjson/cJSON.c third_party/cjson/LICENSE
CRYPTO_SRC = portable/vkcrypto.c
CRYPTO_DEPS = portable/vkcrypto.h
NATIVE_SRC = portable/vknative.c
NATIVE_DEPS = portable/vknative.h portable/vknative_abi.h
MODULE_SRC = portable/vkmodules.c
MODULE_DEPS = portable/vkmodules.h
PACKAGE_SRC = portable/vkpackage.c
PACKAGE_DEPS = portable/vkpackage.h
PYTHON_SRC = portable/vkpython.c
PYTHON_DEPS = portable/vkpython.h portable/python_runtime.py
EMULATOR_SRC = portable/vkemulator.c
SDL3_PREFIX ?=
all: $(APP) $(LAUNCHER) vk vkport

$(SODIUM)/lib/libsodium.a:
	portable/build-sodium.sh mac

portable-test: vk $(SODIUM)/lib/libsodium.a
	$(CC) -std=c11 -Wall -Wextra -Werror -O1 -pthread -fsanitize=address,undefined -I$(SODIUM)/include portable/vkport.c $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -lm -o /tmp/vkport-test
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
	$(CC) -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined $(AI_SRC) portable/ai_test.c -o /tmp/vektkove-ai-test
	node portable/ai_integration_test.mjs /tmp/vektkove-ai-test ./vk ./vkport

$(APP): $(LAUNCHER) VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) Vektkove.m third_party/mini3d/mini3d.c third_party/mini3d/LICENSE Info.plist Makefile
	mkdir -p Vektkove.app/Contents/MacOS
	mkdir -p Vektkove.app/Contents/Resources
	mkdir -p Vektkove.app/Contents/Helpers
	rm -rf Vektkove.app/Contents/Helpers/VektkoveLauncher.app
	cp -R VektkoveLauncher.app Vektkove.app/Contents/Helpers/VektkoveLauncher.app
	cp Info.plist Vektkove.app/Contents/Info.plist
	cp third_party/mini3d/LICENSE Vektkove.app/Contents/Resources/Mini3D-LICENSE.txt
	cp third_party/cjson/LICENSE Vektkove.app/Contents/Resources/cJSON-LICENSE.txt
	$(CC) $(CFLAGS) -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(AI_SRC) $(NATIVE_SRC) $(MODULE_SRC) -o "$@"

$(LAUNCHER): VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) Vektkove.m third_party/mini3d/mini3d.c third_party/mini3d/LICENSE LauncherInfo.plist Makefile
	mkdir -p VektkoveLauncher.app/Contents/MacOS
	mkdir -p VektkoveLauncher.app/Contents/Resources
	cp LauncherInfo.plist VektkoveLauncher.app/Contents/Info.plist
	cp third_party/mini3d/LICENSE VektkoveLauncher.app/Contents/Resources/Mini3D-LICENSE.txt
	cp third_party/cjson/LICENSE VektkoveLauncher.app/Contents/Resources/cJSON-LICENSE.txt
	$(CC) $(CFLAGS) -DVEKTKOVE_LAUNCHER -framework Cocoa -framework AVFoundation -framework QuartzCore -framework UniformTypeIdentifiers -framework ModelIO VKEngine.m Vektkove.m $(AI_SRC) $(NATIVE_SRC) $(MODULE_SRC) -o "$@"

vk: VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) vk.m Makefile $(SODIUM)/lib/libsodium.a
	$(CC) $(CFLAGS) -pthread -I$(SODIUM)/include -framework Foundation VKEngine.m vk.m $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(SODIUM)/lib/libsodium.a -o "$@"

vkport: portable/vkport.c portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) $(EMULATOR_SRC) portable/vkemulator.h Makefile $(SODIUM)/lib/libsodium.a
	$(CC) $(CFLAGS) -pthread -I$(SODIUM)/include portable/vkport.c $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -lm -o "$@"

vkport-emulator: portable/vkport.c portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(CRYPTO_SRC) $(CRYPTO_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) $(PACKAGE_SRC) $(PACKAGE_DEPS) $(PYTHON_SRC) $(PYTHON_DEPS) $(EMULATOR_SRC) portable/vkemulator.h Makefile $(SODIUM)/lib/libsodium.a
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DVK_USE_SDL3 -pthread -I$(SODIUM)/include -I$(SDL3_PREFIX)/include portable/vkport.c $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -lm -o "$@"

emulator-test: $(EMULATOR_SRC) portable/vkemulator.h portable/vkemulator_test.c
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DVK_USE_SDL3 -I$(SDL3_PREFIX)/include portable/vkemulator.c portable/vkemulator_test.c -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -o /tmp/vkemulator-test
	SDL_VIDEODRIVER=dummy /tmp/vkemulator-test

emulator-integration-test: $(EMULATOR_SRC) portable/vkemulator.h portable/vkport_emulator_test.c portable/triangle.obj $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(SODIUM)/lib/libsodium.a
	@test -n "$(SDL3_PREFIX)" || { echo "Set SDL3_PREFIX to an SDL3 development installation." >&2; exit 1; }
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -DVK_USE_SDL3 -pthread -Ideps/sodium-mac/include -I$(SDL3_PREFIX)/include portable/vkport_emulator_test.c $(AI_SRC) $(CRYPTO_SRC) $(NATIVE_SRC) $(MODULE_SRC) $(PACKAGE_SRC) $(PYTHON_SRC) $(EMULATOR_SRC) $(SODIUM)/lib/libsodium.a -L$(SDL3_PREFIX)/lib -Wl,-rpath,$(SDL3_PREFIX)/lib -lSDL3 -lm -o /tmp/vkport-emulator-test
	SDL_VIDEODRIVER=dummy /tmp/vkport-emulator-test

engine_test: VKEngine.m VKEngine.h portable/vkcodec.h $(AI_SRC) $(AI_DEPS) $(NATIVE_SRC) $(NATIVE_DEPS) $(MODULE_SRC) $(MODULE_DEPS) engine_test.m Makefile
	$(CC) $(CFLAGS) -framework Foundation VKEngine.m engine_test.m $(AI_SRC) $(NATIVE_SRC) $(MODULE_SRC) -o "$@"

test: all engine_test
	@test "`./vk --version`" = "Vektkove 2.1.1"
	@test "`./vkport --version`" = "Vektkove 2.1.1"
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
	@test `./vk keywords | wc -l | tr -d ' '` -eq 1710
	@test "`./vkport keyword-count`" = "`./vk keywords | wc -l | tr -d ' '`"