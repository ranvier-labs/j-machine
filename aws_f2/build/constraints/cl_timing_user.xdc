# The shell supplies clk_main_a0 at 250 MHz. Retain an alias so later target
# timing constraints can refer to it without replacing the shell clock.
set clk_main_a0 [get_clocks -of_objects [get_ports clk_main_a0]]

# Asynchronous shell reset enters a dedicated 2-stage ASYNC_REG synchronizer
# (rst_main_n_sync1 / rst_main_n_sync) before feeding platform_reset_q.
set_false_path -from [get_ports rst_main_n] \
    -to [get_cells -quiet -hier -filter {NAME =~ *rst_main_n_sync*}]

# Static IDs and asynchronous diagnostic status / VLED shell outputs do not
# require single-cycle synchronous closure against external shell timing.
set_false_path -to [get_ports -quiet {
  cl_sh_id0[*]
  cl_sh_id1[*]
  cl_sh_status0[*]
  cl_sh_status1[*]
  cl_sh_status2[*]
  cl_sh_status_vled[*]
}]
