// NEXTMegaCD control processor: SNESNext's (from PCENext's, from
// AmigaNext's; same registers, so the firmware library is shared), with the
// Mega CD's drive link added (registers 0x30-0x32) and an 8 KB backup RAM
// port (0x26-0x28).
//
// PCENext control processor (from AmigaNext's; same registers, so the
// firmware library is shared).  Added: 0x1C core_cfg, 0x1D core_status.
//
// AmigaNext control processor.
//
// On MiSTer an ARM Linux program (Main_MiSTer) loads the Kickstart, feeds
// floppy tracks, sends configuration, drives the OSD and turns USB/PS2
// input into Amiga key codes.  The Next has no such processor, so this
// small PicoRV32 system (firmware in fw/) does the same jobs and talks to
// the Minimig core over the same 16-bit host port the ARM uses.
//
// Memory map
//   0x0000_0000  96 KB block RAM (code, data, stack), loaded from fw.hex
//   0x1000_0000  peripherals (32-bit registers, see below)
//
// GPL-3.0

module host_soc #(
	parameter FW_HEX    = "fw.hex",
	parameter RAM_WORDS = 24576,      // 96 KB
	parameter MS_DIV    = 28374,      // clk / 1 kHz - 1
	parameter UART_DIV  = 245,        // clk / 115200 - 1
	parameter STACK     = 32'h0001_8000
)(
	input             clk,          // clk_sys
	input             reset,

	// Minimig host port
	output reg        io_uio = 0,
	output reg        io_fpga = 0,
	output reg        io_osd = 0,
	output reg        io_strobe = 0,
	output reg [15:0] io_din = 0,
	input      [15:0] io_dout,
	input             io_wait,

	// Minimig keyboard / mouse
	output reg  [7:0] kbd_mouse_data = 0,
	output reg  [1:0] kbd_mouse_type = 0,
	output reg        kbd_mouse_level = 0,
	output reg  [2:0] mouse_buttons = 0,

	// SD card (SPI)
	output reg        sd_cs_n = 1,
	output reg        sd_card = 0,       // which SD card sd_cs_n selects: 0 = SD0, 1 = SD1
	output reg        sd_flash = 0,      // 1: sd_cs_n selects the configuration flash instead (read only use)
	output reg        sd_sclk = 0,
	output reg        sd_mosi = 1,
	input             sd_miso,

	// PS/2 (two channels: 0 keyboard, 1 mouse), open drain
	input       [1:0] ps2_clk_in,
	input       [1:0] ps2_dat_in,
	output reg  [1:0] ps2_clk_low = 0,
	output reg  [1:0] ps2_dat_low = 0,

	// Next membrane keyboard, joysticks, buttons
	input      [55:0] keyb_matrix,
	input       [5:0] joy_l,
	input       [5:0] joy_r,
	input       [2:0] buttons,      // {reset, multiface, divmmc}, 1 = pressed

	// misc
	output reg        uart_tx = 1,
	input             fdd_led,
	input             aga_build,
	output reg  [7:0] post_code = 0,
	output            trap,
	output reg  [7:0] misc = 0,      // [0] scanlines, [1] VGA 50 Hz only, ...

	// SRAM test port (A500 build, while the Amiga is halted)
	output reg        tst_req_t = 0,
	input             tst_ack_t,
	output reg [23:1] tst_addr = 0,
	output reg        tst_fast = 0,
	output reg        tst_we = 0,
	output reg [15:0] tst_wdata = 0,
	input      [15:0] tst_rdata,

	// CD32 (AGA build): Akiko host bridge and CD audio FIFO
	output reg  [3:0] ak_cs = 0,
	output reg        ak_wr = 0,
	output reg        ak_rd = 0,
	output reg [15:0] ak_din = 0,
	input      [15:0] ak_dout,
	input       [6:0] ak_status,
	output reg        cdda_wr = 0,
	output reg [15:0] cdda_din = 0,
	output reg        cdda_flush = 0,
	output reg        cdda_dmode = 0,  // (0.48) the ring holds a .chd's data sectors, let out one a grant
	output reg        cdda_grant = 0,
	input      [31:0] ring_stat,       // (0.50) read at 0x35 for the menu's readout; the read pulses ring_rd
	output reg        ring_rd = 0,

	// joystick buttons remapped to keys by the firmware: raw state in, mask out
	input      [23:0] joy_raw,        // [21:11] right port, [10:0] left port (Minimig _joy bit order, 1 = pressed); [23:22] the pads' Mode buttons, right and left (0.20)
	output reg [21:0] joy_mask = 0,   // 1 = hide this input from the Amiga

	// video options: [1:0] scanlines (0 off, 1 25 %, 2 50 %, 3 75 %), [2] HDMI fit
	// all 754 pixels, [8:3] HDMI crop start (17 = centred), [9] status boxes
	output reg [15:0] video_cfg = 16'h0008,

	// core control (PCENext): written by the firmware, meaning set by the core
	output reg [31:0] core_cfg = 0,
	// SNESNext 0.17: pad button map (register 0x29), 3 bits per SNES button
	// [2:0] A [5:3] B [8:6] X [11:9] Y [14:12] L [17:15] R [20:18] Select
	// [23:21] Start; each picks a pad button: 0 B (fire 1), 1 C (fire 2),
	// 2 A, 3 X, 4 Y, 5 Z, 6 Start, 7 Mode
	output reg [23:0] pad_map = 24'd0,          // NEXTMegaCD: the cartridge settings (megacdnext_core.v)
	// NEXTMegaCD 0.67: the pads' buttons remapped (0x2E [23:0], 0x2F [47:24]):
	// 4 bits for each Mega Drive button (MiSTer's order, R L D U A B C Start
	// Mode X Y Z), the pad button it comes from (0-5 the stick's R L D U and
	// fires 1, 2 (a pad's C, B), 6-11 Z Y X A Start Mode; 12-15 none).  Reset:
	// as wired before (md_pad).
	output reg [47:0] btn_map = 48'h678BA4593210,
	// SNESNext 0.18: MSU-1 (msu1.v and the core's audio player)
	//   0x2A W  msu_cmd (toggles msu_cmd_t)   R  msu_r0: events and settings
	//   0x2B W  msu_aw  (toggles msu_aw_t)    R  msu_r1: the data port offset
	//   0x2C                                  R  msu_r2: the audio player
	output reg  [7:0] msu_cmd = 0,
	output reg        msu_cmd_t = 0,
	output reg [17:0] msu_aw = 0,
	output reg        msu_aw_t = 0,
	input      [31:0] msu_r0,
	input      [31:0] msu_r1,
	input      [31:0] msu_r2,
	// 0x2D W  [24] stream: the SD burst receiver's data goes straight into the
	//         SRAM from byte address [21:0] on (even; it wraps inside its
	//         32 KB), 512 bytes a burst, through the test port's writes
	//      R  [0] a burst is under way
	input      [31:0] core_status,
	input      [31:0] core_status2,
	// CD drive link (PCENext; MiSTer's hps_ext CD channel).  Firmware side:
	//   0x20 W  {dm[10], type[9:8] (1 data, 2 CD audio, 3 subcode), byte[7:0]}
	//   0x21 W  {region[17], data-out request[16], message[15:8], status[7:0]}
	//   0x22 R  {pending[31], sector taken[30], 22'd0, event[7:0]}: event 0
	//           command, 1 data out, FF reset; reading clears [31:30]
	//   0x23..0x25 R  command / data-out bytes 0-3, 4-7, 8-11
	output reg        cd_dat_wr = 0,
	output reg [10:0] cd_dat = 0,
	output reg        cd_stat_wr = 0,
	output reg [17:0] cd_stat = 0,
	input      [95:0] cd_comm,
	input             cd_comm_send,
	input      [79:0] cd_dout,
	input             cd_dout_send,
	input             cd_dat_req,
	input             cd_reset,
	// CD backup RAM (8 KB, NEXTMegaCD) access:
	//   0x26 W  address;  0x27 W  write a byte there, R  read it (both step the address)
	//   0x28 R  [0] written by the console since the last read
	output reg [12:0] brm_a = 0,
	output reg        brm_we = 0,
	output reg  [7:0] brm_wd = 0,
	input       [7:0] brm_q,
	input             brm_dirty,
	output reg        brm_dirty_clr = 0,

	// NEXTMegaCD: the Mega CD's drive (MiSTer's hps_ext CD channel and its
	// ioctl downloads; Main_MiSTer's megacd.cpp is the firmware's model)
	//   0x30 W  a word for the CD controller: [15:0] the word, [17:16] what
	//           it is (1 data sector, 2 CD audio sector, 3 subcode); a write
	//           waits until the last word's strobe (8 clocks) is over
	//   0x31 R  [31] a new drive command (read clears), [30] the drive was
	//           reset (read clears), [29] the CD audio buffer has room for a
	//           sector, [7:0] command bits 39:32
	//   0x32 R  command bits 31:0
	//   0x31 W  status [7:0] bits 39:32, [8] the sector is data (DM)
	//   0x32 W  status bits 31:0, and the drive's status is sent
	output reg        cdc_wr = 0,
	output reg  [1:0] cdc_kind = 0,
	output reg [15:0] cdc_d = 0,
	output reg        cdc_sos = 0,     // (0.48) the word is a sector's first (always so for the firmware's)
	input      [39:0] cdd_comm,
	input             cdd_send,
	input             mcd_rst_n,
	input             cdda_ready,
	output reg [39:0] cdd_stat = 40'h0F_0000_000B,
	output reg        cdd_dm = 0,
	output reg        cdd_rec = 0,

	// NEXTMegaCD 0.20: the Pi accelerator's serial line (its GPIO 14 and 15),
	// for CHD discs (fw/pi.c; the Pi's side is pi/mcdpi.c)
	input             pi_rx,
	output reg        pi_tx = 1,
	// 0.37: the Pi's GPIO 17, its mini UART's RTS: "full" (flow control)
	input             pi_rts
);

// ---------------------------------------------------------------- CPU
wire        mem_valid, mem_instr;
reg         mem_ready;
wire [31:0] mem_addr, mem_wdata;
wire  [3:0] mem_wstrb;
reg  [31:0] mem_rdata;

picorv32 #(
	.COMPRESSED_ISA    (1),          // RV32C: the firmware is ~25 % smaller
	.ENABLE_COUNTERS   (0),          // NEXTMegaCD 0.21: the firmware reads no counter
	.ENABLE_COUNTERS64 (0),
	.ENABLE_REGS_16_31 (1),
	.ENABLE_REGS_DUALPORT(1),
	.BARREL_SHIFTER    (0),          // NEXTMegaCD 0.11: shifts a bit at a time (room for the VDP)
	.ENABLE_MUL        (0),
	.ENABLE_FAST_MUL   (0),          // NEXTMegaCD 0.21: multiplications in software (fw/lib.c), ~300 LUTs saved
	.ENABLE_DIV        (0),          // NEXTMegaCD: divisions in software (fw/lib.c), 370 LUTs saved
	.CATCH_MISALIGN    (0),
	.CATCH_ILLINSN     (0),
	.PROGADDR_RESET    (32'h0000_0000),
	.STACKADDR         (STACK)
) cpu (
	.clk       (clk),
	.resetn    (~reset),
	.trap      (trap),
	.mem_valid (mem_valid),
	.mem_instr (mem_instr),
	.mem_ready (mem_ready),
	.mem_addr  (mem_addr),
	.mem_wdata (mem_wdata),
	.mem_wstrb (mem_wstrb),
	.mem_rdata (mem_rdata),
	.mem_la_read(), .mem_la_write(), .mem_la_addr(), .mem_la_wdata(), .mem_la_wstrb(),
	.pcpi_valid(), .pcpi_insn(), .pcpi_rs1(), .pcpi_rs2(),
	.pcpi_wr(1'b0), .pcpi_rd(32'd0), .pcpi_wait(1'b0), .pcpi_ready(1'b0),
	.irq(32'd0), .eoi(),
	.trace_valid(), .trace_data()
);

// ---------------------------------------------------------------- RAM
wire        sel_ram = (mem_addr[31:28] == 4'h0);
wire        sel_io  = (mem_addr[31:28] == 4'h1);
reg  [31:0] ram_q;
reg         ram_ack = 0;
wire        ram_wr  = mem_valid & sel_ram & ~ram_ack & ~mem_ready;

always @(posedge clk) begin
	ram_ack <= 0;
	if (ram_wr) ram_ack <= 1;
end

`ifdef FW_BANKED
// SuperGrafx build: banks of 1K x 32, one block RAM each, loaded from
// fw_a.hex, fw_b.hex, ... (fw/Makefile SGX=1).  A single array of an odd
// depth can take more block RAMs than it needs, and this build has none to
// spare.
localparam BANKS = RAM_WORDS / 1024;
wire [31:0] bank_q [0:BANKS-1];
reg   [4:0] bank_sel = 0;
genvar bi;
generate for (bi = 0; bi < BANKS; bi = bi + 1) begin : fwram
	(* ram_style = "block" *) reg [31:0] bram [0:1023];
	reg [31:0] q;
	localparam [7:0] LETTER = 8'd97 + bi;
	initial $readmemh({"fw_", LETTER, ".hex"}, bram);
	wire we = ram_wr && mem_addr[16:12] == bi;
	always @(posedge clk) begin
		if (we & mem_wstrb[0]) bram[mem_addr[11:2]][ 7: 0] <= mem_wdata[ 7: 0];
		if (we & mem_wstrb[1]) bram[mem_addr[11:2]][15: 8] <= mem_wdata[15: 8];
		if (we & mem_wstrb[2]) bram[mem_addr[11:2]][23:16] <= mem_wdata[23:16];
		if (we & mem_wstrb[3]) bram[mem_addr[11:2]][31:24] <= mem_wdata[31:24];
		q <= bram[mem_addr[11:2]];
	end
	assign bank_q[bi] = q;
end endgenerate
always @(posedge clk) bank_sel <= mem_addr[16:12];
always @(*) ram_q = (bank_sel < BANKS) ? bank_q[bank_sel] : 32'd0;
`else
(* ram_style = "block" *) reg [31:0] ram [0:RAM_WORDS-1];
initial $readmemh(FW_HEX, ram);

always @(posedge clk) begin
	if (ram_wr) begin
		if (mem_wstrb[0]) ram[mem_addr[16:2]][ 7: 0] <= mem_wdata[ 7: 0];
		if (mem_wstrb[1]) ram[mem_addr[16:2]][15: 8] <= mem_wdata[15: 8];
		if (mem_wstrb[2]) ram[mem_addr[16:2]][23:16] <= mem_wdata[23:16];
		if (mem_wstrb[3]) ram[mem_addr[16:2]][31:24] <= mem_wdata[31:24];
	end
	ram_q <= ram[mem_addr[16:2]];
end
`endif

// ---------------------------------------------------------------- PS/2
wire [7:0] ps2_byte [0:1];
wire [1:0] ps2_stb;

ps2_rx ps2k (.clk(clk), .ps2_clk(ps2_clk_in[0]), .ps2_dat(ps2_dat_in[0]), .data(ps2_byte[0]), .strobe(ps2_stb[0]));
ps2_rx ps2m (.clk(clk), .ps2_clk(ps2_clk_in[1]), .ps2_dat(ps2_dat_in[1]), .data(ps2_byte[1]), .strobe(ps2_stb[1]));

reg [7:0] fifo [0:1][0:15];
reg [3:0] fifo_wp [0:1];
reg [3:0] fifo_rp [0:1];
initial begin fifo_wp[0] = 0; fifo_wp[1] = 0; fifo_rp[0] = 0; fifo_rp[1] = 0; end

// ---------------------------------------------------------------- timers
reg [31:0] ms = 0;
reg [16:0] ms_div = 0;
always @(posedge clk) begin
	if (ms_div == MS_DIV) begin ms_div <= 0; ms <= ms + 1'd1; end
	else ms_div <= ms_div + 1'd1;
end

// ---------------------------------------------------------------- SPI
// The flash guard.  Bytes the firmware sends to the configuration flash
// (sd_flash) are checked before they go: the first after chip select must be
// one of the commands this core uses, and a program or erase must be for an
// address from 0x01100000 up (the Next's own firmware and cores, slots 0 to
// 7, are below it).  Anything else deselects the flash with nothing sent,
// which makes it drop the command.
reg  [1:0] fl_n = 0;              // bytes sent since chip select (3: three or more)
reg        fl_wr = 0;             // the command programs or erases
wire [7:0] fl_b = mem_wdata[7:0];
wire       fl_cmd_wr = (fl_b == 8'h12) | (fl_b == 8'h21) | (fl_b == 8'hDC);   // page program, 4 KB erase, 64 KB erase (4-byte address)
wire       fl_cmd_ok = fl_cmd_wr | (fl_b == 8'h9F) | (fl_b == 8'h05) | (fl_b == 8'h15) | (fl_b == 8'h13) | (fl_b == 8'hFF) |
                       (fl_b == 8'h06) | (fl_b == 8'h04);                      // ID, status, configuration, read, end continuous mode, write enable / disable
wire       fl_bad = (fl_n == 2'd0 && !fl_cmd_ok) | (fl_wr && fl_n == 2'd1 && fl_b != 8'h01) | (fl_wr && fl_n == 2'd2 && fl_b < 8'h10);

reg  [7:0] spi_div = 8'd35;        // 28.375 / (2*(35+1)) ~ 394 kHz
reg  [7:0] spi_cnt = 0;
reg  [7:0] spi_sr = 0;
reg  [3:0] spi_bits = 0;
reg        spi_busy = 0;

// SPI burst receive (SD data blocks): the engine clocks out 0xFF bytes back
// to back and packs them into 32-bit words (first byte in bits 7:0) that the
// CPU reads from register 0x18; a read waits until a word is ready.
reg  [9:0] burst_n = 0;          // bytes still to clock
reg  [1:0] bidx = 0;
reg [31:0] bacc = 0, bout = 0;
reg        bout_v = 0, bpend = 0;
// CRC16 (CCITT, as SD data blocks carry) over every bit of the burst: a block
// received whole with its two CRC bytes leaves 0
reg [15:0] bcrc = 0;
// stream (0.22, MSU-1): each word of a burst's first 128 is written to the
// SRAM as two 16-bit words, instead of waiting for the firmware to read it
reg        str_on = 0;
reg [21:1] str_a = 0;
reg  [7:0] str_n = 0;            // words of the block still to come
reg  [1:0] str_st = 0;
// the next word of the ring: the two 32 KB rings at 0x3D0000 / 0x3D8000 wrap
// in 15 bits, the 256 KB data ring at 0x380000 (0.27) in 18
function [21:1] str_nx(input [21:1] a);
	str_nx = a[18] ? {a[21:15], a[14:1] + 14'd1} : {a[21:18], a[17:1] + 17'd1};
endfunction
wire [21:1] str_a1 = str_nx(str_a);

// ---------------------------------------------------------------- UART (115200 8N1)
reg  [9:0] uart_sr = 10'h3FF;
reg  [3:0] uart_n = 0;
reg  [9:0] uart_div = 0;
wire       uart_busy = (uart_n != 0);

// ---------------------------------------------------------------- host port
reg  [2:0] hst = 0;
reg [15:0] host_rdata = 0;

// ---------------------------------------------------------------- bus
wire [5:0] reg_a = mem_addr[7:2];
reg        io_ack = 0;
reg [31:0] mem_rdata_io = 0;

integer ch;

// ---------------------------------------------------------------- the Pi's serial line (0.20)
//   0x33 W  send a byte [7:0] (the write waits while the last one goes out)
//        R  [8] a byte came, [7:0] it (reading takes it)
//   0x34 W  [15:0] a bit's time in clocks less one, [16] sectors go to the CD
//           controller (0: they are thrown away), [17] raw: every byte goes
//           to the FIFO (the Pi's console), [18] restart the framer, empty
//           the FIFO
//           [19] flow control: a byte waits to start while the Pi's RTS
//           (GPIO 17) is not at [20], its "send" level (0.37)
//        R  [7:0] sectors finished (sent or thrown away), [8] one is coming
//           in, [9] a byte is going out, [10] the RTS pin now
// The framer: the Pi's packets are a type, a length (2 bytes, low first)
// and the payload, all into a 64-byte FIFO for the firmware, except types
// D1 (a data sector) and A1 (CD audio): 2352 bytes with no length, which go
// to the CD controller as words, first byte low, as the firmware's own
// writes to 0x30 do.  So a sector never passes through the firmware's RAM.
reg [15:0] pi_div = 16'd466;     // 115200 baud
reg        pi_gate = 0, pi_raw = 1;
reg  [2:0] prx_s = 3'b111;
reg [15:0] prx_c = 0;
reg  [3:0] prx_n = 0;            // 0 waiting, 1 start bit, 2-9 data bits, 10 stop bit
reg  [7:0] prx_sr = 0;
reg        prx_stb = 0;
always @(posedge clk) begin
	prx_s   <= {prx_s[1:0], pi_rx};
	prx_stb <= 0;
	if (prx_n == 4'd0) begin
		if (prx_s[2:1] == 2'b10) begin prx_n <= 4'd1; prx_c <= {1'b0, pi_div[15:1]}; end
	end
	else if (prx_c != 16'd0) prx_c <= prx_c - 16'd1;
	else begin
		prx_c <= pi_div;
		if (prx_n == 4'd1 && prx_s[2]) prx_n <= 4'd0;                         // a glitch
		else if (prx_n == 4'd10) begin prx_n <= 4'd0; prx_stb <= prx_s[2]; end  // (no stop bit: dropped)
		else begin
			if (prx_n != 4'd1) prx_sr <= {prx_s[2], prx_sr[7:1]};
			prx_n <= prx_n + 4'd1;
		end
	end
end
reg  [7:0] pfifo [0:63];
reg  [5:0] pf_w = 0, pf_r = 0;
reg  [2:0] pfr = 0;              // 0 type, 1 length low, 2 length high, 3 payload, 4 sector
reg [15:0] pf_n = 0;
reg  [7:0] pf_lo = 0;
reg        pf_half = 0, pf_audio = 0;
reg  [7:0] pf_secs = 0;
reg  [9:0] ptx_sr = 10'h3FF;
reg  [3:0] ptx_n = 0;
reg [15:0] ptx_c = 0;
// 0.37: flow control.  The Pi's mini UART has an 8-byte FIFO and Linux
// doesn't always empty it in time at 2.8 Mbit/s; with its auto-RTS on
// (pi/mcdpi.c), RTS leaves the send level when 4 bytes are waiting, and a
// byte doesn't start until it is back.  (At most ~37 ms held: a Pi that
// stopped answering can't stop the control CPU for good.)
reg        pi_flow = 0, pi_go = 0;
reg  [2:0] prts_s = 0;
reg        ptx_hold = 0;
reg [11:0] ptx_holds = 0;          // 0.40: bytes the Pi's RTS held back (for the menu's readout)
reg [20:0] ptx_hc = 0;
wire       ptx_busy = (ptx_n != 4'd0);
// 0.56: bytes to the Pi wait in a 512-byte buffer (LUT RAM): the firmware
// writes a piece of the .chd at once and reads the next from the SD card
// while it goes out (it waited for each byte: the line was idle during each
// read, ~167 KB/s of its ~290, too slow for a .chd's CD audio)
reg  [7:0] tq [0:511];
reg  [8:0] tq_w = 0, tq_r = 0;
wire       tq_empty = (tq_w == tq_r);
wire       tq_full  = (tq_w + 9'd1 == tq_r);
wire       prx_sec  = (prx_sr == 8'hD1) | (prx_sr == 8'hA1);

// ---------------------------------------------------------------- Mega CD drive link
reg  [3:0] cdc_n = 0;            // the CD controller's strobe: clocks left
reg  [3:0] rec_n = 0;            // the status strobe
reg  [1:0] cmd_old = 0;
reg        rst_old = 1;
reg        cmd_new = 0, rst_ev = 0;
reg [39:0] cmd_buf = 0;
reg  [7:0] stat_hi = 0;
wire       cmd_in = cdd_send & ~cmd_old[1];
wire       rst_in = rst_old & ~mcd_rst_n;

reg  [3:0] cd_old = 0;
reg        cd_pend = 0, cd_taken = 0;
wire       cd_new = (cd_comm_send & ~cd_old[0]) | (cd_dout_send & ~cd_old[1]) | (cd_reset & ~cd_old[3]);
wire       cd_tk  = cd_dat_req & ~cd_old[2];
reg  [7:0] cd_evt = 0;
reg [95:0] cd_buf = 0;

always @(posedge clk) begin
	io_ack    <= 0;
	cd_dat_wr  <= 0;
	cd_stat_wr <= 0;
	brm_dirty_clr <= 0;
	if (brm_we) brm_a <= brm_a + 13'd1;
	brm_we <= 0;
	cd_old <= {cd_reset, cd_dat_req, cd_dout_send, cd_comm_send};
	if (cd_comm_send & ~cd_old[0])      begin cd_buf <= cd_comm;          cd_evt <= 8'h00; cd_pend <= 1; end
	else if (cd_dout_send & ~cd_old[1]) begin cd_buf <= {16'd0, cd_dout}; cd_evt <= 8'h01; cd_pend <= 1; end
	else if (cd_reset & ~cd_old[3])     begin cd_evt <= 8'hFF; cd_pend <= 1; end
	if (cd_dat_req & ~cd_old[2]) cd_taken <= 1;
	io_strobe <= 0;
	// (Mega CD: the strobes last 8 clocks, as MegaCD.sv stretches them)
	if (cdc_n != 0) cdc_n <= cdc_n - 4'd1; else cdc_wr <= 0;

	// the Pi's line: out
	prts_s <= {prts_s[1:0], pi_rts};
	if (ptx_hold) begin
		ptx_c <= 16'd0;
		ptx_hc <= ptx_hc + 21'd1;
		if (!pi_flow || prts_s[2] == pi_go || &ptx_hc) ptx_hold <= 0;
		else if (ptx_hc == 21'd0) ptx_holds <= ptx_holds + 12'd1;   // (0.57: wraps; the firmware takes differences)
	end
	else if (ptx_busy) begin
		if (ptx_c == pi_div) begin
			ptx_c  <= 16'd0;
			pi_tx  <= ptx_sr[0];
			ptx_sr <= {1'b1, ptx_sr[9:1]};
			ptx_n  <= ptx_n - 4'd1;
		end
		else ptx_c <= ptx_c + 16'd1;
	end
	else if (!tq_empty) begin
		ptx_sr <= {1'b1, tq[tq_r], 1'b0}; tq_r <= tq_r + 9'd1;
		ptx_n <= 4'd10; ptx_c <= 16'd0; ptx_hold <= 1; ptx_hc <= 0;
	end
	// in: the framer
	if (prx_stb) begin
		if (pi_raw || (pfr != 3'd4 && !(pfr == 3'd0 && prx_sec))) begin
			pfifo[pf_w] <= prx_sr;
			if (pf_w + 6'd1 != pf_r) pf_w <= pf_w + 6'd1;    // (full: lost)
		end
		if (!pi_raw) case (pfr)
			3'd0: if (prx_sec) begin pfr <= 3'd4; pf_audio <= ~prx_sr[6]; pf_n <= 16'd2351; pf_half <= 0; end
			      else pfr <= 3'd1;
			3'd1: begin pf_n[7:0] <= prx_sr; pfr <= 3'd2; end
			3'd2: begin pf_n[15:8] <= prx_sr; pfr <= ({prx_sr, pf_n[7:0]} == 16'd0) ? 3'd0 : 3'd3; end
			3'd3: begin pf_n <= pf_n - 16'd1; if (pf_n == 16'd1) pfr <= 3'd0; end
			default: begin
				pf_half <= ~pf_half;
				if (!pf_half) pf_lo <= prx_sr;
				else if (pi_gate) begin
					cdc_d <= {prx_sr, pf_lo}; cdc_kind <= pf_audio ? 2'd2 : 2'd1;
					cdc_wr <= 1; cdc_n <= 4'd8; cdc_sos <= pf_n == 16'd2350;
				end
				pf_n <= pf_n - 16'd1;
				if (pf_n == 16'd0) begin pfr <= 3'd0; pf_secs <= pf_secs + 8'd1; end
			end
		endcase
	end
	if (rec_n != 0) rec_n <= rec_n - 4'd1; else cdd_rec <= 0;
	cmd_old <= {cmd_old[0], cdd_send};
	rst_old <= mcd_rst_n;
	if (cmd_in) begin cmd_buf <= cdd_comm; cmd_new <= 1; end
	if (rst_in) rst_ev <= 1;
	ak_wr     <= 0;
	ak_rd     <= 0;
	cdda_wr   <= 0;
	cdda_flush <= 0;
	cdda_grant <= 0;
	ring_rd <= 0;

	// PS/2 receive into FIFOs
	for (ch = 0; ch < 2; ch = ch + 1)
		if (ps2_stb[ch] && (fifo_wp[ch] + 4'd1) != fifo_rp[ch]) begin
			fifo[ch][fifo_wp[ch]] <= ps2_byte[ch];
			fifo_wp[ch] <= fifo_wp[ch] + 4'd1;
		end

	// SPI engine (mode 0)
	if (spi_busy) begin
		if (spi_cnt == spi_div) begin
			spi_cnt <= 0;
			if (!sd_sclk) sd_sclk <= 1;
			else begin
				// The card's bit is taken at the end of its clock period, as the
				// clock is driven low again (0.25).  Until 0.24 it was taken as
				// the clock went high, half a period after the card was told to
				// put it out: 23 ns at the MSU-1 stream's 21 MHz, which a card's
				// 14 ns plus the board's own delays can miss.  Then every block
				// failed its CRC, the stream fell back to 10.7 MHz, and that is
				// too slow for a video in the .msu.
				sd_sclk <= 0;
				spi_sr  <= {spi_sr[6:0], sd_miso};
				if (bpend) bcrc <= {bcrc[14:0], 1'b0} ^ ((bcrc[15] ^ sd_miso) ? 16'h1021 : 16'h0000);
				if (spi_bits == 4'd7) spi_busy <= 0;
				else begin
					spi_bits <= spi_bits + 4'd1;
					sd_mosi  <= spi_sr[6];
				end
			end
		end
		else spi_cnt <= spi_cnt + 8'd1;
	end

	// stream: the word in bout to the SRAM (the receiver waits while bout_v)
	case (str_st)
		2'd0: if (str_on && bout_v) begin
			if (str_n == 0) bout_v <= 0;       // (the CRC's bytes: checked, not stored)
			else begin
				tst_addr <= {2'b00, str_a}; tst_wdata <= bout[15:0]; tst_we <= 1;
				tst_req_t <= ~tst_req_t; str_st <= 2'd1;
			end
		end
		2'd1: if (tst_req_t == tst_ack_t) begin
			tst_addr <= {2'b00, str_a1}; tst_wdata <= bout[31:16];
			tst_req_t <= ~tst_req_t; str_st <= 2'd2;
		end
		default: if (tst_req_t == tst_ack_t) begin
			str_a <= str_nx(str_a1);
			str_n <= str_n - 8'd1;
			bout_v <= 0; str_st <= 2'd0;
		end
	endcase

	// burst: capture the finished byte, start the next one
	if (bpend && !spi_busy) begin
		bpend <= 0;
		if (bidx == 2'd3 || burst_n == 0) begin
			// a full word, or the last bytes of the burst
			bout   <= (bidx == 2'd0) ? {24'd0, spi_sr} :
			          (bidx == 2'd1) ? {16'd0, spi_sr, bacc[7:0]} :
			          (bidx == 2'd2) ? {8'd0, spi_sr, bacc[15:0]} : {spi_sr, bacc[23:0]};
			bout_v <= 1;
			bidx   <= 0;
		end
		else begin
			bacc[bidx*8 +: 8] <= spi_sr;
			bidx <= bidx + 2'd1;
		end
	end
	else if (!bpend && !spi_busy && burst_n != 0 && (!bout_v || (bidx != 2'd3 && burst_n != 10'd1))) begin
		spi_sr <= 8'hFF; sd_mosi <= 1'b1;
		spi_bits <= 0; spi_cnt <= 0; spi_busy <= 1;
		bpend <= 1;
		burst_n <= burst_n - 10'd1;
	end

	// UART
	if (uart_busy) begin
		if (uart_div == UART_DIV) begin
			uart_div <= 0;
			uart_tx  <= uart_sr[0];
			uart_sr  <= {1'b1, uart_sr[9:1]};
			uart_n   <= uart_n - 4'd1;
		end
		else uart_div <= uart_div + 1'd1;
	end

	// host port word transfer: strobe, wait for the core, latch its reply
	case (hst)
		1: hst <= 2;
		2: hst <= 3;
		3: if (~io_wait) begin host_rdata <= io_dout; hst <= 4; end
		4: begin hst <= 0; io_ack <= 1; end
		default: ;
	endcase

	if (mem_valid & sel_io & ~io_ack & ~mem_ready & (hst == 0) & ~(~|mem_wstrb & (reg_a == 6'h18) & ~bout_v) &
	    ~(|mem_wstrb & (reg_a == 6'h30) & (cdc_wr | cdc_n != 0 | pfr == 3'd4)) &
	    ~(|mem_wstrb & (reg_a == 6'h33) & tq_full) &
	    ~(|mem_wstrb & (reg_a == 6'h34) & (mem_wdata[15:0] != pi_div) & (ptx_busy | ~tq_empty))) begin   // (a new speed: once all have gone)
		if (|mem_wstrb) begin
			case (reg_a)
				6'h00: {io_osd, io_fpga, io_uio} <= mem_wdata[2:0];
				6'h01: begin io_din <= mem_wdata[15:0]; io_strobe <= 1; hst <= 1; end
				6'h02: if (!spi_busy) begin
				           if (sd_flash && !sd_cs_n && fl_bad) sd_cs_n <= 1;    // the guard: deselect, send nothing
				           else begin
				               spi_sr <= mem_wdata[7:0]; sd_mosi <= mem_wdata[7];
				               spi_bits <= 0; spi_cnt <= 0; spi_busy <= 1;
				               if (fl_n != 2'd3) fl_n <= fl_n + 2'd1;
				               if (fl_n == 2'd0) fl_wr <= fl_cmd_wr;
				           end
				       end
				6'h03: begin sd_cs_n <= mem_wdata[0]; sd_card <= mem_wdata[1]; sd_flash <= mem_wdata[2]; spi_div <= mem_wdata[15:8]; fl_n <= 0; fl_wr <= 0; end
				6'h08: begin
				           kbd_mouse_data  <= mem_wdata[7:0];
				           kbd_mouse_type  <= mem_wdata[9:8];
				           kbd_mouse_level <= ~kbd_mouse_level;
				       end
				6'h09: mouse_buttons <= mem_wdata[2:0];
				6'h0A: {ps2_dat_low, ps2_clk_low} <= mem_wdata[3:0];
				6'h0B: if (!uart_busy) begin uart_sr <= {1'b1, mem_wdata[7:0], 1'b0}; uart_n <= 4'd10; uart_div <= 0; end
				6'h0C: misc <= mem_wdata[7:0];
				6'h12: post_code <= mem_wdata[7:0];
				6'h0F: {tst_fast, tst_addr} <= {mem_wdata[24], mem_wdata[23:1]};   // byte address, [24] fast block
				6'h10: begin tst_wdata <= mem_wdata[15:0]; tst_we <= 1; tst_req_t <= ~tst_req_t; end
				6'h11: begin tst_we <= 0; tst_req_t <= ~tst_req_t; end
				6'h18: begin burst_n <= mem_wdata[9:0]; bidx <= 0; bout_v <= 0; bcrc <= 0; str_n <= 8'd128; end
				6'h2D: begin str_on <= mem_wdata[24]; str_a <= mem_wdata[21:1]; end
				6'h19: joy_mask <= mem_wdata[21:0];
				6'h1B: video_cfg <= mem_wdata[15:0];
				6'h1C: core_cfg <= mem_wdata;
				6'h29: pad_map <= mem_wdata[23:0];
				6'h2E: btn_map[23:0] <= mem_wdata[23:0];
				6'h2F: btn_map[47:24] <= mem_wdata[23:0];
				6'h2A: begin msu_cmd <= mem_wdata[7:0]; msu_cmd_t <= ~msu_cmd_t; end
				6'h2B: begin msu_aw <= mem_wdata[17:0]; msu_aw_t <= ~msu_aw_t; end
				6'h20: begin cd_dat <= mem_wdata[10:0]; cd_dat_wr <= 1; end
				6'h21: begin cd_stat <= mem_wdata[17:0]; cd_stat_wr <= 1; end
				6'h26: brm_a <= mem_wdata[12:0];
				// (0.14: the Mega CD drive's registers, missing until now: the
				// drive never answered on the Next, so the BIOS hung)
				6'h30: begin cdc_d <= mem_wdata[15:0]; cdc_kind <= mem_wdata[17:16]; cdc_wr <= 1; cdc_n <= 4'd8; cdc_sos <= 1; end
				6'h31: begin stat_hi <= mem_wdata[7:0]; cdd_dm <= mem_wdata[8]; end
				6'h32: begin cdd_stat <= {stat_hi, mem_wdata}; cdd_rec <= 1; rec_n <= 4'd8; end
				6'h33: begin tq[tq_w] <= mem_wdata[7:0]; tq_w <= tq_w + 9'd1; end
				6'h34: begin
				           pi_div <= mem_wdata[15:0]; pi_gate <= mem_wdata[16]; pi_raw <= mem_wdata[17];
				           pi_flow <= mem_wdata[19]; pi_go <= mem_wdata[20];
				           if (mem_wdata[18]) begin pfr <= 3'd0; pf_r <= pf_w; end
				       end
				6'h27: begin brm_wd <= mem_wdata[7:0]; brm_we <= 1; end
				6'h13: ak_cs <= mem_wdata[3:0];
				6'h14: begin ak_din <= mem_wdata[15:0]; ak_wr <= 1; end
				6'h16: begin cdda_din <= mem_wdata[15:0]; cdda_wr <= 1; end
				6'h17: begin cdda_flush <= mem_wdata[0]; cdda_dmode <= mem_wdata[1]; cdda_grant <= mem_wdata[2]; end
				default: ;
			endcase
			// host data writes ack when the transfer finishes; SPI writes ack at once
			if (reg_a != 6'h01) io_ack <= 1;
		end
		else begin
			case (reg_a)
				6'h01: mem_rdata_io <= {16'd0, host_rdata};
				6'h02: mem_rdata_io <= {23'd0, spi_busy, spi_sr};
				6'h04: begin
				           mem_rdata_io <= (fifo_rp[0] != fifo_wp[0]) ? {23'd0, 1'b1, fifo[0][fifo_rp[0]]} : 32'd0;
				           if (fifo_rp[0] != fifo_wp[0]) fifo_rp[0] <= fifo_rp[0] + 4'd1;
				       end
				6'h05: begin
				           mem_rdata_io <= (fifo_rp[1] != fifo_wp[1]) ? {23'd0, 1'b1, fifo[1][fifo_rp[1]]} : 32'd0;
				           if (fifo_rp[1] != fifo_wp[1]) fifo_rp[1] <= fifo_rp[1] + 4'd1;
				       end
				6'h06: mem_rdata_io <= keyb_matrix[31:0];
				6'h07: mem_rdata_io <= {8'd0, keyb_matrix[55:32]};
				6'h0A: mem_rdata_io <= {28'd0, ps2_dat_in, ps2_clk_in};
				6'h0B: mem_rdata_io <= {31'd0, uart_busy};
				6'h0D: mem_rdata_io <= {11'd0, aga_build, fdd_led, buttons, 2'd0, joy_r, 2'd0, joy_l};
				6'h0E: mem_rdata_io <= ms;
				6'h10: mem_rdata_io <= {16'd0, tst_rdata};
				6'h11: mem_rdata_io <= {31'd0, tst_req_t ^ tst_ack_t};
				6'h14: begin mem_rdata_io <= {16'd0, ak_dout}; ak_rd <= 1; end   // the byte, then pop
				6'h15: mem_rdata_io <= {25'd0, ak_status};
				6'h18: begin mem_rdata_io <= bout; bout_v <= 0; end
				6'h1A: mem_rdata_io <= {8'd0, joy_raw};
				6'h1F: mem_rdata_io <= {31'd0, |bcrc};          // 1 = the last burst failed its CRC
				6'h1C: mem_rdata_io <= core_cfg;
				6'h2A: mem_rdata_io <= msu_r0;
				6'h2B: mem_rdata_io <= msu_r1;
				6'h2C: mem_rdata_io <= msu_r2;
				6'h2D: mem_rdata_io <= {31'd0, burst_n != 0 || bpend || bout_v || str_st != 0};
				6'h1D: mem_rdata_io <= core_status;
				6'h1E: mem_rdata_io <= core_status2;
				6'h22: begin mem_rdata_io <= {cd_pend, cd_taken, 22'd0, cd_evt}; cd_pend <= cd_new; cd_taken <= cd_tk; end   // an event arriving now stays
				6'h23: mem_rdata_io <= cd_buf[31:0];
				6'h24: mem_rdata_io <= cd_buf[63:32];
				6'h25: mem_rdata_io <= cd_buf[95:64];
				6'h27: begin mem_rdata_io <= {24'd0, brm_q}; brm_a <= brm_a + 13'd1; end
				6'h28: begin mem_rdata_io <= {31'd0, brm_dirty}; brm_dirty_clr <= 1; end
				6'h31: begin mem_rdata_io <= {cmd_new, rst_ev, cdda_ready, 21'd0, cmd_buf[39:32]}; cmd_new <= cmd_in; rst_ev <= rst_in; end
				6'h32: mem_rdata_io <= cmd_buf[31:0];
				6'h35: begin mem_rdata_io <= ring_stat; ring_rd <= 1; end
				6'h33: begin
				           mem_rdata_io <= {23'd0, pf_r != pf_w, pfifo[pf_r]};
				           if (pf_r != pf_w) pf_r <= pf_r + 6'd1;
				       end
				6'h34: mem_rdata_io <= {ptx_holds, 9'd0, prts_s[2], ptx_busy | ~tq_empty, pfr == 3'd4, pf_secs};
				default: mem_rdata_io <= 32'd0;
			endcase
			io_ack <= 1;
		end
	end
end

always @(*) begin
	mem_ready = ram_ack | io_ack;
	mem_rdata = sel_ram ? ram_q : mem_rdata_io;
end

endmodule
