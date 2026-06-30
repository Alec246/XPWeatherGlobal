/*
 * mapwin.h - In-sim, real-time, Vulkan/Metal-safe weather map window.
 *
 * Draws a colour-coded heatmap of the live weather grid using only
 * XPLMDrawString + XPLMDrawTranslucentDarkBox (the backend-independent drawing
 * primitives), so it works under OpenGL, Vulkan and Metal. Updates every frame
 * from the currently applied grid; a clickable selector switches the field and
 * vertical level.
 */
#ifndef MAPWIN_H
#define MAPWIN_H

#ifdef __cplusplus
extern "C" {
#endif

void mapwin_create(void);
void mapwin_destroy(void);
void mapwin_toggle(void);
int  mapwin_visible(void);

#ifdef __cplusplus
}
#endif

#endif /* MAPWIN_H */
