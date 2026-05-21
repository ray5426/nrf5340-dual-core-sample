# SPDX-License-Identifier: Apache-2.0

# Pattern mirrors multicore sysbuild style: add custom CPUNET image.
ExternalZephyrProject_Add(
  APPLICATION net_blinky
  SOURCE_DIR ${APP_DIR}/child_image/net_blinky
  BOARD ${SB_CONFIG_REMOTE_BOARD}
  BOARD_REVISION ${BOARD_REVISION}
)

if(SB_CONFIG_PARTITION_MANAGER)
  set_property(GLOBAL APPEND PROPERTY PM_DOMAINS CPUNET)
  set_property(GLOBAL APPEND PROPERTY PM_CPUNET_IMAGES net_blinky)
  set_property(GLOBAL PROPERTY DOMAIN_APP_CPUNET net_blinky)
  set(CPUNET_PM_DOMAIN_DYNAMIC_PARTITION net_blinky CACHE INTERNAL "")
endif()

# Ensure netcore image is configured/flashed before app-core image.
sysbuild_add_dependencies(CONFIGURE ${DEFAULT_IMAGE} net_blinky)
sysbuild_add_dependencies(FLASH ${DEFAULT_IMAGE} net_blinky)
