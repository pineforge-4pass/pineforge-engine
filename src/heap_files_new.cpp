#include <pineforge/detail/heap_files.hpp>

// For the blocks of a library or a program that carries the engine. It stands in a file of its own, so the
// linker takes it out of the archive only where nobody has brought a definition.
#if PINEFORGE_HEAP_FILES_NEW
__attribute__((weak)) void* operator new(std::size_t bytes) { return pineforge::detail::HeapFiles::allocate(bytes); }
#endif
