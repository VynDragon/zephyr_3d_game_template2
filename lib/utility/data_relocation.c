#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(engine_data_relocation);

/* Set by the linker, see engine_data.ld */
extern char __engine_data_start[];
extern char __engine_data_end[];
extern char __engine_data_load_start[];

#ifdef CONFIG_MEMC
BUILD_ASSERT(CONFIG_ENGINE_DATA_RELOCATION_INIT_PRIORITY > CONFIG_MEMC_INIT_PRIORITY,
	     "The data must be relocated after the memory controllers are initialized");
#endif

/* Copies the relocated read-only data from the ROM image to the region it runs from */
static int engine_data_relocate(void)
{
	const size_t size = __engine_data_end - __engine_data_start;

	memcpy(__engine_data_start, __engine_data_load_start, size);

	if (memcmp(__engine_data_start, __engine_data_load_start, size) != 0) {
		LOG_ERR("Relocated data region does not hold its data");
		return -EIO;
	}

	LOG_INF("Relocated %u bytes of data", (unsigned int)size);

	return 0;
}

SYS_INIT(engine_data_relocate, POST_KERNEL, CONFIG_ENGINE_DATA_RELOCATION_INIT_PRIORITY);
