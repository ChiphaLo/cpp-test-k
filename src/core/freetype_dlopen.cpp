// FreeType, loaded on first use instead of at start-up.
//
// Only report drawing needs FreeType, and linking it makes every start load
// it with bzip2 and brotli. With KOIPY_FREETYPE_DLOPEN the FreeType entry
// points the project uses are defined here and forward to libfreetype.so.6,
// opened the first time any of them is called.
#if defined(KOIPY_FREETYPE_DLOPEN)

#include <dlfcn.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H

#include <initializer_list>

namespace {

struct FreetypeApi {
    FT_Error (*init_freetype)(FT_Library*) = nullptr;
    FT_Error (*done_freetype)(FT_Library) = nullptr;
    FT_Error (*new_memory_face)(FT_Library, const FT_Byte*, FT_Long, FT_Long, FT_Face*) = nullptr;
    FT_Error (*done_face)(FT_Face) = nullptr;
    FT_UInt (*get_char_index)(FT_Face, FT_ULong) = nullptr;
    FT_Error (*load_glyph)(FT_Face, FT_UInt, FT_Int32) = nullptr;
    FT_Error (*outline_decompose)(FT_Outline*, const FT_Outline_Funcs*, void*) = nullptr;
    void* (*get_sfnt_table)(FT_Face, FT_Sfnt_Tag) = nullptr;
    bool ok = false;
};

template <class F>
bool bind(void* lib, const char* name, F& fn) {
    fn = reinterpret_cast<F>(dlsym(lib, name));
    return fn != nullptr;
}

FreetypeApi load() {
    FreetypeApi api;
    void* lib = nullptr;
    for (const char* name : {"libfreetype.so.6", "libfreetype.so"}) {
        lib = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (lib) break;
    }
    if (!lib) return api;
    api.ok = bind(lib, "FT_Init_FreeType", api.init_freetype) && bind(lib, "FT_Done_FreeType", api.done_freetype) &&
             bind(lib, "FT_New_Memory_Face", api.new_memory_face) && bind(lib, "FT_Done_Face", api.done_face) &&
             bind(lib, "FT_Get_Char_Index", api.get_char_index) && bind(lib, "FT_Load_Glyph", api.load_glyph) &&
             bind(lib, "FT_Outline_Decompose", api.outline_decompose) &&
             bind(lib, "FT_Get_Sfnt_Table", api.get_sfnt_table);
    return api;  // the library stays open for the life of the process
}

const FreetypeApi* ft_api() {
    static const FreetypeApi api = load();
    return api.ok ? &api : nullptr;
}

}  // namespace

extern "C" {

FT_Error FT_Init_FreeType(FT_Library* alibrary) {
    const FreetypeApi* api = ft_api();
    return api ? api->init_freetype(alibrary) : FT_Err_Cannot_Open_Resource;
}

FT_Error FT_Done_FreeType(FT_Library library) {
    const FreetypeApi* api = ft_api();
    return api ? api->done_freetype(library) : FT_Err_Invalid_Library_Handle;
}

FT_Error FT_New_Memory_Face(FT_Library library, const FT_Byte* file_base, FT_Long file_size, FT_Long face_index,
                            FT_Face* aface) {
    const FreetypeApi* api = ft_api();
    return api ? api->new_memory_face(library, file_base, file_size, face_index, aface)
               : FT_Err_Invalid_Library_Handle;
}

FT_Error FT_Done_Face(FT_Face face) {
    const FreetypeApi* api = ft_api();
    return api ? api->done_face(face) : FT_Err_Invalid_Face_Handle;
}

FT_UInt FT_Get_Char_Index(FT_Face face, FT_ULong charcode) {
    const FreetypeApi* api = ft_api();
    return api ? api->get_char_index(face, charcode) : 0;
}

FT_Error FT_Load_Glyph(FT_Face face, FT_UInt glyph_index, FT_Int32 load_flags) {
    const FreetypeApi* api = ft_api();
    return api ? api->load_glyph(face, glyph_index, load_flags) : FT_Err_Invalid_Face_Handle;
}

FT_Error FT_Outline_Decompose(FT_Outline* outline, const FT_Outline_Funcs* func_interface, void* user) {
    const FreetypeApi* api = ft_api();
    return api ? api->outline_decompose(outline, func_interface, user) : FT_Err_Invalid_Outline;
}

void* FT_Get_Sfnt_Table(FT_Face face, FT_Sfnt_Tag tag) {
    const FreetypeApi* api = ft_api();
    return api ? api->get_sfnt_table(face, tag) : nullptr;
}

}  // extern "C"

#endif  // KOIPY_FREETYPE_DLOPEN
