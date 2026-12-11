// Every file of the production platform_io adapter, compiled into the one translation unit that
// includes this after defining its syscall substitutions. Providing all the adapter's symbols keeps
// the copies in bmoe_core's static archive unselected. A new pio_*.cpp is listed here too.
#include "../core/src/io/pio_cgroup.cpp"
#include "../core/src/io/pio_file.cpp"
#include "../core/src/io/pio_lock.cpp"
#include "../core/src/io/pio_memory.cpp"
#include "../core/src/io/pio_process.cpp"
#include "../core/src/io/pio_vm.cpp"
