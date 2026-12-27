if(CONFIG_LALAPAD_CRASHREC)
  zephyr_library_named(lalapad_crashrec)
  zephyr_library_sources(crashrec.c)
  # RAM の先頭側に記録領域を置く(ブートローダーが使う 0x20008000 付近より手前)
  zephyr_linker_sources(RAM_SECTIONS crashrec.ld)
  # 記録されたアドレスを関数名に直せるよう、シンボル一覧をビルドログに出す
  set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
    COMMAND ${CMAKE_NM} -n --defined-only ${KERNEL_ELF_NAME})
endif()

if(CONFIG_LALAPAD_BATTERY_SOURCE_GUARD)
  target_sources(app PRIVATE battery_guard.c)
  zephyr_ld_options(-Wl,--wrap=zmk_split_transport_central_peripheral_event_handler)
endif()
