# libcoop.so: the SA:COOP client as an AML mod for GTA SA DE Android (arm64). Build: sh android/build.sh
LOCAL_PATH := $(call my-dir)/..
rwildcard = $(foreach d,$(wildcard $(1)/*),$(call rwildcard,$(d),$(2)) $(filter $(subst *,%,$(2)),$(d)))

include $(CLEAR_VARS)
LOCAL_MODULE := coop

# Files that are Windows only (their Android counterpart is the *_android.cpp next to them, or nothing).
WIN_ONLY := \
    src/client/app/entry/dllmain.cpp \
    src/client/app/crash-handler/CrashHandler.cpp \
    src/client/shared/game/de/Addr.cpp \
    src/client/shared/lib/memory/Memory.cpp \
    src/client/shared/lib/firewall/Firewall.cpp \
    src/common/api/nat-traversal/NatTraversal.cpp \
    src/client/shared/ui/input/Input.cpp

SRC := $(call rwildcard,$(LOCAL_PATH)/src/common,*.cpp) $(call rwildcard,$(LOCAL_PATH)/src/client,*.cpp)
LOCAL_SRC_FILES := $(filter-out $(WIN_ONLY),$(SRC:$(LOCAL_PATH)/%=%)) \
    $(addprefix third_party/enet/,callbacks.c compress.c host.c list.c packet.c peer.c protocol.c unix.c) \
    src/client/app/resources/RcBlobs_android.S \
    android/mod/logger.cpp android/mod/config.cpp \
    src/server/app/server/Server.cpp src/server/app/server/InProcess.cpp \
    src/server/features/internet/Internet.cpp src/server/shared/api/turn-relay/TurnRelay.cpp \
    src/server/shared/api/turn-relay/Digest_posix.cpp

LOCAL_C_INCLUDES := $(LOCAL_PATH)/src $(LOCAL_PATH)/src/client $(LOCAL_PATH)/third_party/enet/include $(LOCAL_PATH)/android $(LOCAL_PATH)/src/server
LOCAL_CFLAGS := -O2 -g -DCOOP_CLIENT -DHAS_SOCKLEN_T -fno-strict-aliasing -fvisibility=hidden \
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-invalid-offsetof -Wno-unused-function
LOCAL_CPPFLAGS := -include $(LOCAL_PATH)/android/compat.h -std=gnu++20 -fexceptions -frtti
LOCAL_LDLIBS := -llog -landroid -laaudio -lz
LOCAL_LDFLAGS := -Wl,--exclude-libs,ALL  # libc++ stays private: other mods bring their own
include $(BUILD_SHARED_LIBRARY)
