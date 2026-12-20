zephyr_library()
zephyr_library_sources(
utility.c
default_scene.c
logo_scene.c
filters.c
blit.c
)

if (CONFIG_SOC_SERIES_RP2350)

	set(rp2_common_dir ${ZEPHYR_HAL_RPI_PICO_MODULE_DIR}/src/rp2_common)
	set(rp2xxx_dir ${ZEPHYR_HAL_RPI_PICO_MODULE_DIR}/src/${CONFIG_SOC_SERIES})
	set(common_dir ${ZEPHYR_HAL_RPI_PICO_MODULE_DIR}/src/common)

	zephyr_include_directories(
	    ${rp2xxx_dir}/hardware_regs/include
		${rp2xxx_dir}/hardware_structs/include
	)
	zephyr_library_sources(rp2350.c)

endif()

if(CONFIG_ENGINE_DATA_RELOCATION)
    zephyr_library_sources(data_relocation.c)

    # One pair of input section lines per file pattern of the option
    separate_arguments(engine_data_files UNIX_COMMAND "${CONFIG_ENGINE_DATA_RELOCATION_FILES}")
    set(ENGINE_DATA_RELOCATION_INPUTS "")
    foreach(pattern IN LISTS engine_data_files)
        string(APPEND ENGINE_DATA_RELOCATION_INPUTS
               "\t\"${pattern}\"(.rodata)\n\t\"${pattern}\"(\".rodata.*\")\n")
    endforeach()
    configure_file(engine_data.ld.in ${CMAKE_CURRENT_BINARY_DIR}/engine_data.ld @ONLY)
    zephyr_linker_sources(ROM_SECTIONS ${CMAKE_CURRENT_BINARY_DIR}/engine_data.ld)
endif()
