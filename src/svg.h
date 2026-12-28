// A drawing (SVG) written the way Direct2D can draw it. Its SVG has no style sheets, no text, and none
// of CSS' newer colors: the rules of <style> go into each element's own style, a text becomes the
// outlines of its letters, in the same place among the shapes and with the same paint, and colors are
// written as #rrggbb.
#pragma once

#include <string>

struct PlainSvg {
  std::string text;    // the drawing, as it was when Direct2D draws all of it
  bool exact = true;   // false when it uses something Chrono does not draw (a mask, a filter, a pattern…)
};

// `width` and `height`: what a percentage is of, in the drawing's own units. Not for the window's
// thread: finding the fonts of a text may take a moment.
PlainSvg plainSvg(std::string source, float width, float height);
