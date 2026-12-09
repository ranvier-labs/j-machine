# AWS F2 (AMD Virtex UltraScale+ VU47P) Small Shell SLR floorplanning template.
#
# The 8x8x8 J-Machine mesh slices naturally along the Z dimension so that only
# Z-axis router links cross Super Logic Region (SLR) boundaries:
#   SLR0: z = 0..2 (192 nodes, co-located with shell OCL/PCIM interfaces)
#   SLR1: z = 3..5 (192 nodes)
#   SLR2: z = 6..7 (128 nodes)
#
# Placement is intentionally left unconstrained until post-synthesis utilization
# confirms the exact LUT/FF/BRAM budget per SLR. Uncomment the pblock commands
# below to lock Z-slices to VU47P SLRs during PnR:
#
# create_pblock pblock_jmesh_slr0
# resize_pblock pblock_jmesh_slr0 -add {SLR0}
# add_cells_to_pblock pblock_jmesh_slr0 [get_cells -quiet -hier -regexp {.*core/mesh/gen_z\[[0-2]\]\..*}]
#
# create_pblock pblock_jmesh_slr1
# resize_pblock pblock_jmesh_slr1 -add {SLR1}
# add_cells_to_pblock pblock_jmesh_slr1 [get_cells -quiet -hier -regexp {.*core/mesh/gen_z\[[3-5]\]\..*}]
#
# create_pblock pblock_jmesh_slr2
# resize_pblock pblock_jmesh_slr2 -add {SLR2}
# add_cells_to_pblock pblock_jmesh_slr2 [get_cells -quiet -hier -regexp {.*core/mesh/gen_z\[[6-7]\]\..*}]
