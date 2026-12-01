#include <mimalloc.h>

// The module owns this private allocator. All clients have released its objects before dlclose.
__attribute__((constructor)) static void configure_module_allocator(void) {
    mi_option_enable(mi_option_destroy_on_exit);
}
