/* Read-only data of the files of CONFIG_ENGINE_DATA_RELOCATION_FILES: it runs from the
 * region chosen with CONFIG_ENGINE_DATA_RELOCATION_REGION and is stored in the ROM image.
 * It is not copied at early boot, as the region may not be usable yet: a POST_KERNEL
 * init function does it, see data_relocation.c.
 */
SECTION_DATA_PROLOGUE(.engine_data,,)
{
	__engine_data_start = .;
	CONFIG_ENGINE_DATA_RELOCATION_FILES(.rodata)
	CONFIG_ENGINE_DATA_RELOCATION_FILES(".rodata.*")
	. = ALIGN(4);
	__engine_data_end = .;
} GROUP_DATA_LINK_IN(CONFIG_ENGINE_DATA_RELOCATION_REGION, ROMABLE_REGION)

__engine_data_load_start = LOADADDR(.engine_data);
