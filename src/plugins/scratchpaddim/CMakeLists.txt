#######################################
# Effect
# No KCM: configuration lives in the [Scratchpad] group of kineticwe.kwe and
# is edited by kinetic-settings.

set(scratchpaddim_SOURCES
    main.cpp
    scratchpaddim.cpp
)

kwin_add_builtin_effect(scratchpaddim ${scratchpaddim_SOURCES})
target_link_libraries(scratchpaddim PRIVATE
    kwin

    KF6::ConfigCore
)
