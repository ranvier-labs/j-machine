# Populate the HDK post-encryption source directory. The common AWS build flow
# sets src_post_enc_dir, HDK_SHELL_DESIGN_DIR, HDK_SHELL_DIR, CL_DIR, and ENCRYPT.
set existing_files [glob -nocomplain -directory $src_post_enc_dir -- *]
if {[llength $existing_files] != 0} {
  file delete -force -- {*}$existing_files
}

set interfaces_dir [file join $HDK_SHELL_DESIGN_DIR interfaces]
foreach template {
  unused_ddr_template.inc
  unused_cl_sda_template.inc
  unused_apppf_irq_template.inc
  unused_dma_pcis_template.inc
} {
  file copy -force -- [file join $interfaces_dir $template] $src_post_enc_dir
}

foreach source {
  cl_id_defines.vh
  cl_j_machine.sv
  cl_j_machine_ocl.sv
  j_machine_f2_core.sv
  j_machine_f2_pcim_memory.sv
} {
  file copy -force -- [file join $CL_DIR design $source] $src_post_enc_dir
}

foreach source {
  j_machine_pkg.sv
  mdp_network_input.sv
  mdp_network_output.sv
  mdp_message_unit.sv
  j_mdp_core.sv
  j_mesh_router.sv
  j_node.sv
  j_machine_mesh.sv
} {
  file copy -force -- [file join $CL_DIR design rtl $source] $src_post_enc_dir
}

set copied_files [glob -nocomplain -directory $src_post_enc_dir -- *]
if {[llength $copied_files] != 0} {
  exec chmod +w -- {*}$copied_files
}
if {$ENCRYPT} {
  set enc_files [glob -nocomplain -directory $src_post_enc_dir -- *.v *.sv *.vh *.inc]
  if {[llength $enc_files] != 0} {
    encrypt -k [file join $HDK_SHELL_DIR build scripts vivado_keyfile.txt] \
        -lang verilog -quiet {*}$enc_files
  }
}
