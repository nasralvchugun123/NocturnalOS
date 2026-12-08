
list(APPEND SOURCE
    nvme_admin.c
    nvme_ctrl.c
    nvme_dma.c
    nvme_driver.c
    nvme_flush.c
    nvme_ident.c
    nvme_io.c
    nvme_miniport.c
    nvme_pci.c
    nvme_prp.c
    nvme_queue.c
    nvme_regs.c
    nvme_reset.c
    nvme_scsi.c
    nvme_scsi_inquiry.c
    nvme_scsi_misc.c
    nvme_scsi_mode.c
    nvme_scsi_rw.c
    nvme_scsi_unmap.c
    nvme_sense.c
    nvme_timer.c
    nvme_util.c
    nvmestorm.h)

add_library(nvmestorm MODULE ${SOURCE} nvmestorm.rc)
set_module_type(nvmestorm kernelmodedriver)
add_importlibs(nvmestorm scsiport ntoskrnl hal)
add_cd_file(TARGET nvmestorm DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/nvmestorm.inf DESTINATION reactos/inf FOR all)
add_registry_inf(nvmestorm_reg.inf)
