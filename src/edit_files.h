// The editor's files (Chrono 1's edit.rs, whose originals and records these are too: a
// photo saved with one goes back with the other). "Guardar" writes over the photo itself once a copy
// of it as it was is in a hidden folder beside it, "Originales de Chrono", which keeps the first
// original however many times the photo is saved again; "Volver a la original" puts that copy back;
// "Guardar copia" writes a new file. The photo's EXIF goes along, upright and without its preview.
//
// An original is found by the photo's name, so beside each one a record (`<name>.chrono`) says which
// photo Chrono wrote in its place, by size and date. A photo that is no longer that one (deleted, and
// another with its name put there) has no original: "Volver a la original" is not offered, and
// "Guardar" keeps the old original under another name before it keeps the new photo's. An original
// with no record, from before them, is trusted.
//
// What can fail answers with an error to show, or an empty string.
#pragma once

#include "common.h"

struct Upright;

namespace edit {

// What the editor opens (not a GIF, whose animation would be lost, or an SVG), and what it writes: an
// AVIF is only saved as a copy.
bool editable(const std::wstring& ext);
bool writable(const std::wstring& ext);
// A PNG or a WebP that moves, read from its first chunks: the editor would save its first frame alone.
bool animated(const std::wstring& photo);
// A TIFF of several pages (a scan, a fax), of which the editor would save the first alone.
bool severalPages(const std::wstring& photo);

std::wstring backupOf(const std::wstring& photo);  // where the photo's original is, or would be
bool hasBackup(const std::wstring& photo);

std::wstring replace(const std::wstring& photo, const Upright& pixels);
std::wstring restore(const std::wstring& photo);
std::wstring saveCopy(const std::wstring& photo, const Upright& pixels, const std::wstring& dest);

}  // namespace edit
