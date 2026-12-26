/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * What Calm Camera offers other mods: the service "calm-camera/shoulder" (openrac_api.service_find).
 * All of it is for the game's thread. */
#ifndef CALM_CAMERA_SERVICE_H
#define CALM_CAMERA_SERVICE_H

#include <stdint.h>

typedef struct calm_camera_shoulder {
    uint32_t size;
    /* Brings the camera over his shoulder. Asked again each tick for as long as it is wanted; it
     * glides there and, once nobody asks, back. `side` to his right (below 0: left), `up` above the
     * usual point, `distance` behind it, in the game's units; `speed` scales the right stick;
     * `plain` not 0: the view goes where the stick is pushed, whatever the game's invert options. */
    void (*ask)(float side, float up, float distance, float speed, int plain);
    /* The view shown last. Returns how far over the shoulder it is, 0 to 1, or -1 while Calm Camera
     * does not hold the camera (first person, scenes, vehicles). */
    float (*view)(float eye[3], float forward[3]);
} calm_camera_shoulder;

#endif
