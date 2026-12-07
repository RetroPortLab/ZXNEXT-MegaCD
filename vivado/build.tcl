# NEXTMegaCD Vivado build (non-project mode)
#
#   Vivado Tcl Shell:   cd C:/nextmegacd/vivado
#                       source build.tcl
#   Command Prompt:     vivado -mode batch -source build.tcl
#
# Output: build/nextmegacd.bit.  Needs Vivado 2020.2 or newer (the free
# edition covers the XC7A35T).  The menu firmware comes ready-built
# (fw/hex/fw_?.hex); a newer fw/build/fw_?.hex from your own build is used
# instead.

set start_dir [pwd]
catch {close_design -quiet}
catch {close_project -quiet}
set part xc7a35tcsg324-2
set root [file normalize [file dirname [info script]]/..]
set out  [file normalize [file dirname [info script]]/build]
set name nextmegacd
puts "NEXTMegaCD: Mega Drive + Mega CD build"
file mkdir $out

# ---- the Next's cores screen shows the name in core.cfg: keep the firmware
# version (fw/main.c) on the end of it
set fh [open $root/fw/main.c r]; set fwsrc [read $fh]; close $fh
if {[regexp {#define VERSION "NEXTMegaCD ([0-9.]+)"} $fwsrc -> fwver]} {
	set cfgfile $root/sdcard/machines/megacd/core.cfg
	set fh [open $cfgfile r]; fconfigure $fh -translation binary; set cfgtxt [read $fh]; close $fh
	if {[regexp -line {^name=([^\r\n]*)} $cfgtxt -> corename]} {
		regsub {\s+[0-9]+(\.[0-9]+)+\s*$} $corename "" corename
		regsub -line {^name=[^\r\n]*} $cfgtxt "name=$corename $fwver" newtxt
		if {$newtxt ne $cfgtxt} {
			set fh [open $cfgfile w]; fconfigure $fh -translation binary; puts -nonewline $fh $newtxt; close $fh
		}
		puts "core.cfg: name=$corename $fwver"
	}
}

# ---- sources: MiSTer's MegaCD (srg320): the Mega Drive (rtl/GEN), the
# Mega CD (rtl/MCD, its word RAM and PCM RAM moved to the SRAM), the 68000s
# (rtl/FX68K)
set rtl $root/rtl
# the block RAMs (VHDL-93: shared variables for the true dual-port ones)
read_vhdl $rtl/next_ram.vhd
read_vhdl -vhdl2008 [list \
	$rtl/CEGen.vhd \
	$rtl/GEN/vdp_common.vhd $rtl/GEN/vdp.vhd $rtl/GEN/CART.vhd \
	$rtl/GEN/T80/T80_ALU.vhd $rtl/GEN/T80/T80_MCode.vhd $rtl/GEN/T80/T80_Reg.vhd $rtl/GEN/T80/T80.vhd \
	$rtl/GEN/T80/T80pa.vhd \
	$rtl/MCD/ASIC_PKG.vhd $rtl/MCD/ASIC.vhd $rtl/MCD/CDC.vhd $rtl/MCD/CDDA.vhd $rtl/MCD/PCM.vhd \
	$rtl/MCD/MC68K.vhd $rtl/MCD/MCD.vhd ]

read_verilog -sv [list \
	$rtl/FX68K/fx68k.sv $rtl/FX68K/fx68kAlu.sv $rtl/FX68K/uaddrPla.sv \
	$rtl/GEN/gen.sv $rtl/GEN/gen_io.sv $rtl/GEN/teamplayer.sv $rtl/GEN/multitap.sv $rtl/GEN/lightgun.sv \
	$rtl/cheatcodes.sv $rtl/MCD/CDDA_FIFO.v ]
# (MiSTer's own .v files use SystemVerilog's declarations in unnamed blocks)
read_verilog -sv [list $rtl/GEN/fourway.v $rtl/GEN/genesis_lpf.v $rtl/GEN/audio_iir_filter.v]

# the sound chips: jt12 (YM2612) and jt89 (SN76489), the files their .qip lists
# (as SystemVerilog: jt12_top.v uses its single-number array sizes)
foreach q {jt12/jt12.qip jt89/jt89.qip} {
	set fh [open $rtl/GEN/$q r]; set qip [read $fh]; close $fh
	foreach {- f} [regexp -all -inline {qip_path\)\s+([^\s\]]+\.v)\s*\]} $qip] {
		read_verilog -sv [file join $rtl/GEN [file dirname $q] $f]
	}
}

# ---- the Next side
read_verilog [list \
	$root/next/megacdnext_top.v \
	$root/next/megacdnext_core.v \
	$root/next/clocks_md.v \
	$root/next/video_md.v \
	$root/next/next_io.v \
	$root/next/host_soc.v \
	$root/next/picorv32.v \
	$root/next/osd.v ]
read_verilog -sv [glob $root/next/hdmi/*.sv]

# the 68000's microcode ROMs ($readmemb in fx68k.sv, by file name: copied
# where synthesis runs)
foreach f {microrom.mem nanorom.mem} { file copy -force $rtl/FX68K/$f $out/ }

# the firmware: 13 block RAMs of 1K words (0.20; was 12), fw_a.hex ... (the newer of a
# local fw/build and the committed fw/hex copy)
set fwdir $root/fw/hex
if {[file exists $root/fw/build/fw_a.hex] && [file mtime $root/fw/build/fw_a.hex] > [file mtime $fwdir/fw_a.hex]} {
	set fwdir $root/fw/build
}
puts "firmware: $fwdir/fw_*.hex"
set mems [list $out/microrom.mem $out/nanorom.mem]
foreach f [glob $fwdir/fw_?.hex] { file copy -force $f $out/; lappend mems $out/[file tail $f] }
read_mem $mems

read_xdc $root/vivado/nextmegacd_ks3.xdc

cd $out

# ---- synthesis
synth_design -top megacdnext_top -part $part -flatten_hierarchy rebuilt -directive Default -verilog_define FW_BANKED
write_checkpoint -force $out/post_synth.dcp
report_utilization -file $out/utilization_synth.rpt
# (per module too, so a design that won't place can still be read)
report_utilization -hierarchical -hierarchical_depth 4 -file $out/utilization_synth_hier.rpt

# ---- implementation
opt_design
place_design
phys_opt_design
route_design
write_checkpoint -force $out/post_route.dcp
report_utilization    -file $out/utilization.rpt
report_utilization -hierarchical -hierarchical_depth 4 -file $out/utilization_hier.rpt
report_timing_summary -file $out/timing.rpt -max_paths 20
report_drc            -file $out/drc.rpt

set wns [get_property SLACK [get_timing_paths -max_paths 1 -nworst 1 -setup]]
puts "NEXTMegaCD: worst setup slack $wns ns"
if {$wns < 0} { puts "WARNING: timing not met, see build/timing.rpt" }

# ---- bitstream
set_property BITSTREAM.GENERAL.COMPRESS TRUE [current_design]
write_bitstream -force $out/$name.bit
puts "NEXTMegaCD: wrote $out/$name.bit"
close_design -quiet

cd $start_dir
