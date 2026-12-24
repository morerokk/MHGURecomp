// The custom-driver startup guard (Android; runtime/nvn/vulkan/vk_driver.c): a marker that says a start is on a chosen
// driver and has not shown a frame yet, so that a driver that opens and then fails can't keep the player out of the
// app. See docs/CUSTOM-DRIVERS.md.
//
// A chosen driver can be opened and still be unusable: instance or device selection fails, its own initialisation
// crashes, or it locks the game up before the first frame. Only a driver that can't be opened at all was covered
// before (the game then starts on the system driver). The others left the player with an app that dies at every start
// and no way back to the system driver: the choice is in env.txt, the app opens the driver before any menu exists.
//
// So a start that is about to open a chosen driver writes a durable marker first (fsynced before the driver is opened,
// so it is there even if that open takes the process down), and removes it once the game's first frame is on the
// screen. A marker found at a start then means the last start died on that driver: that start runs on the system
// driver and forgets the choice, which leaves an ordinary start and lets the player choose a driver again.
//
// An ordinary load failure is not a crash: the marker is removed there and the choice kept (the driver is logged and
// the game starts on the system driver, as before). A system start never arms it.
#pragma once
#include <stdbool.h>
#include <stddef.h>

// In the files folder (android_home), beside env.txt and the game's other files.
#define DRIVER_RECOVERY_MARKER "vulkan_driver.pending"
#define DRIVER_RECOVERY_LEGACY "vulkan_driver.txt"
#define DRIVER_RECOVERY_ENV "env.txt"
#define DRIVER_RECOVERY_ENV_KEY "MHGU_VK_DRIVER"

// Is there a marker, i.e. did a start on a chosen driver end before the game's first frame? Its driver into `driver`
// ("" when unreadable). `driver` may be NULL.
bool driver_recovery_interrupted(const char *home, char *driver, size_t size);

// Note the driver about to be opened. Written to a copy, flushed to the disk and renamed, so a process that dies a
// moment later leaves the whole marker, never half of one. False: it couldn't be written (there is then no guard).
bool driver_recovery_arm(const char *home, const char *driver);

// The game's first frame is on the screen: the driver works, nothing is left to recover from.
void driver_recovery_disarm(const char *home);

// After an interrupted start: forget the saved choice, starting on the system driver. env.txt keeps every other line
// (the player's other settings and comments) and both `vulkan_driver.txt` and the marker go, so that neither the legacy
// file nor what the Java side reads back into env.txt at the next start can put the driver back. The marker is removed
// only when no saved choice is left, so a choice that couldn't be cleared is tried again rather than resurrected.
// `cleared` gets what was removed, for the log. True: the marker is gone (the next start is an ordinary one).
bool driver_recovery_forget_choice(const char *home, char *cleared, size_t size);

// Is the file `path` inside the folder `dir`? Both are resolved first, links and `..` included, so two spellings of one
// folder agree: on many devices /data/user/0 is a link to /data/data, and Android's own calls give either (#601).
// False too when either doesn't exist.
bool driver_path_inside(const char *path, const char *dir);
