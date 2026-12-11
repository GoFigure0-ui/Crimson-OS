/* svg.h — SVG pictures (Edition 9 V3.3): drawings made of shapes, either
   written into the page (<svg> ... </svg>) or as picture files (.svg,
   data:image/svg+xml). Drawn by Crimson OS's own code (svg.c) into an
   ordinary picture (image.h), with smoothed edges.

   Understood: <svg> (width, height, viewBox), <g>, <path> (every command,
   curves and arcs), <rect>, <circle>, <ellipse>, <line>, <polyline>,
   <polygon>, <use> (of something with an id); transform (translate,
   scale, rotate, matrix, skewX/Y); fill, stroke, stroke-width, opacity,
   fill-opacity, stroke-opacity, fill-rule, as attributes or in style="";
   currentColor. Not yet: gradients and patterns (a plain colour stands in),
   text, masks, clip paths, filters. */
#ifndef SVG_H
#define SVG_H

struct dom_node;
struct web_image;

/* The size an <svg> element would like to be (from width/height, else
   its viewBox, else 150 x 150 as browsers do). */
void svg_natural_size(struct dom_node *svg, int *w, int *h);

/* Draws an <svg> element (in a page) at w x h; colour is the page's text
   colour there (for currentColor). NULL if out of memory. */
struct web_image *svg_render(struct dom_node *svg, struct dom_node *doc, int w, int h, unsigned colour);

/* Is this text an SVG file? And draws one at its own size (up to max). */
int svg_is_svg(const char *data, long len);
struct web_image *svg_decode(const char *data, long len, int max_side);

#endif
