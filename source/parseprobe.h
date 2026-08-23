#pragma once

#include <cstdint>

// Hooks RAGE's generic object parser and watches what it is asked to build.
//
// Found long ago and then forgotten: the function that turns `setup2.xml` into a
// structure takes a path, a type descriptor and the object to fill --
//
//     parse(context, path, 0, typeDescriptor, out, 1)
//
// If the widget `.ymt` go through the same parser, and in RAGE they normally do,
// a hook there hands over the three things eight rounds of memory scanning could
// not: the moment the object is built, the path so it can be told from every
// other parse, and the object itself as an argument rather than as a search
// result.
//
// This only watches. It logs the paths it sees and, for anything to do with the
// countdown timer, the address it was told to fill.
namespace parseprobe {

// Compiles to nothing without RDR2FF_RESEARCH_TOOLS.
void init(std::uintptr_t module_base);

}  // namespace parseprobe
