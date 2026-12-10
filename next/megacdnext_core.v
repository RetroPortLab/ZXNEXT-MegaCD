// NEXTMegaCD core: MiSTer's MegaCD (srg320) with the Next's I/O.
//
//   gen        the Mega Drive: 68000, Z80, VDP, YM2612, PSG, pads (MiSTer)
//   MCD        the Mega CD: sub 68000, gate array (ASIC) with its graphics
//              engine, CD controller (CDC), RF5C164 PCM, CD audio (MiSTer;
//              its word RAM and PCM RAM moved into the SRAM, see below)
//   host_soc   PicoRV32 control CPU: SD card, menu, loads the BIOS into
//              SRAM, and is the CD drive (reads CUE/BIN images, answers the
//              drive's commands, sends sectors: Main_MiSTer's megacd.cpp)
//   SRAM       BIOS, PRG-RAM, word RAM, PCM RAM, work RAM (map below)
//   block RAM  VRAM 64 KB, Z80 RAM 8 KB, CDC buffer 16 KB, backup RAM 8 KB
//
// Clock: clk_sys is the master clock, 53.8112 MHz (clocks_md.v), for
// everything here: the console's own enables come from it as in MiSTer.
//
// core_cfg (control CPU register 0x1C):
//   [16] run (0 holds the console in reset)   [17] clear the video RAM while held
//   [18] PAL                                   [19] pads off (menu open)
//   [20] swap the joystick ports               [21] Mega Drive pad scan
//   [22] export (overseas) console             [23] 3-button pads
//   [24] high sprite limit                     [25] FM chip YM3438 (else YM2612)
//   [26] CRAM dots                             [27] backup RAM cartridge (128 KB) fitted
// joy_mask (register 0x19) = keyboard pad, Mega Drive order (0.67; fw input.c):
//   [0] R [1] L [2] D [3] U [4] A [5] B [6] C [7] Start [8] Mode [9] X [10] Y [11] Z
//
// SRAM (4 MB, 2M x 16; byte addresses; the 68000's word order: the upper
// byte is the even one):
//   0x000000  BIOS, 128 KB (the main CPU's 000000-01FFFF in CD mode)
//   0x020000  work RAM, 64 KB (main CPU's FF0000-FFFFFF)
//   0x030000  PCM RAM, 64 KB (byte n in the word n/2: even = low byte)
//   0x040000  word RAM bank 0, 128 KB  } in 2M mode the main CPU's 200000-
//   0x060000  word RAM bank 1, 128 KB  } 23FFFF is the two interleaved
//   0x080000  PRG-RAM, 512 KB (sub CPU's 000000-07FFFF)
//   0x100000  the cartridge's ROM, up to 3 MB (0.11)
//
// cart_cfg (register 0x29): [23] a Mega Drive cartridge is in (the console
// boots it, the Mega CD still there behind it); [8:0] its address mask,
// bits 21:13 (the ROM's size rounded up to a power of two, less one)
//
// GPL-3.0

module megacdnext_core #(
	parameter FW_HEX = "fw.hex"
)(
	input         clk_sys,       // 53.8112 MHz
	input         reset,

	// SRAM
	output reg [20:0] sram_a = 0,
	output reg [15:0] sram_dout = 0,
	output reg    sram_dout_en = 0,
	input  [15:0] sram_din,
	output        sram_ce_n,
	output reg    sram_oe_n = 1,
	output reg    sram_we_n = 1,
	output reg    sram_ub_n = 0,
	output reg    sram_lb_n = 0,

	// SD card
	output        sd_cs_n,
	output        sd_cs1_n,
	output        sd_sclk,
	output        sd_mosi,
	input         sd_miso,

	// PS/2
	input   [1:0] ps2_clk_in,
	input   [1:0] ps2_dat_in,
	output  [1:0] ps2_clk_low,
	output  [1:0] ps2_dat_low,

	// Next keyboard, joysticks, buttons
	output  [7:0] keyb_row_n,
	input   [6:0] keyb_col_n,
	input   [5:0] joy_pins,
	output        joy_sel,
	input   [2:0] buttons_n,
	output        uart_tx,
	input         pi_rx,         // 0.20: the Pi accelerator's serial line (CHD discs)
	output        pi_tx,
	input         pi_rts,        // 0.37: the Pi's RTS (GPIO 17): low, it can take more (0.38: the port, which 0.37 left out)

	// video (to video_md, clk_sys)
	output  [3:0] vid_r, vid_g, vid_b,
	output        vid_ce,
	output        vid_hbl, vid_vbl,
	output        vid_hs, vid_vs,
	output        vid_h40, vid_v30,
	output        io_osd,
	output        io_strobe,
	output [15:0] io_din,

	// audio
	output        audio_l,
	output        audio_r,
	output [15:0] pcm_l,
	output [15:0] pcm_r,
	output reg    pcm_ce = 0,

	output  [7:0] misc,
	output [15:0] video_cfg,
	input  [31:0] vid_dbg1,
	input  [31:0] vid_dbg2
);

assign sram_ce_n = 1'b0;

// ------------------------------------------------------------------ control CPU
wire [55:0] keyb_matrix;
wire  [5:0] joy_l, joy_r;
wire  [5:0] ext_l, ext_r;
wire [31:0] core_cfg;
wire [23:0] cart_cfg_h;
wire [21:0] kpad;
wire [47:0] btn_map;
wire        tst_req_t, tst_we;
reg         tst_ack_t = 0;
wire [23:1] tst_addr;
wire [15:0] tst_wdata;
reg  [15:0] tst_rdata = 0;
wire        soc_uart_tx, joy_p7;
wire  [7:0] post_code;
wire [12:0] hbrm_a;
wire        hbrm_we, brm_dirty_clr;
wire  [7:0] hbrm_wd;
wire  [7:0] hbrm_q;
reg         brm_dirty = 0;
wire        cdc_wr;
wire  [1:0] cdc_kind;
wire [15:0] cdc_d;
wire [39:0] cdd_comm, cdd_stat;
wire        cdd_send, cdd_dm, cdd_rec;
wire        mcd_rst_n;
wire        cdda_ready;            // (0.44: the SRAM ring's room, see below)
wire        mcd_cdda_ready;        // the MCD's own CD audio FIFO's
wire        cr_flush, cr_dmode, cr_grant, cdc_sos;
wire        ring_rd;
wire [31:0] ring_stat;
// (0.51) for the menu's readout, per 2^20 clocks (~20 ms): how much of the
// time the word RAMs waited for the SRAM, and how much of it the PCM's
// reads and writes took (out of 128; the most of any window, cleared when read)
reg  [19:0] m_win = 0, m_wc = 0, m_pc = 0;
reg   [6:0] w_max = 0, p_max = 0;

reg [2:0] btn_s1 = 0, btn_s2 = 0;
always @(posedge clk_sys) begin btn_s1 <= ~buttons_n; btn_s2 <= btn_s1; end

wire soc_sd_cs_n, soc_sd_card, soc_flash;
assign sd_cs_n  = soc_sd_cs_n |  soc_sd_card | soc_flash;
assign sd_cs1_n = soc_sd_cs_n | ~soc_sd_card | soc_flash;

localparam FW_WORDS = 13312;    // 52 KB, 13 block RAMs (fw_a.hex ... fw_m.hex; 0.20: the 13th for the Pi's link)
host_soc #(
	.FW_HEX   (FW_HEX),
	.RAM_WORDS(FW_WORDS),
	.MS_DIV   (53810),          // 53.8112 MHz: 53811 clocks a ms
	.UART_DIV (466),            // 467 clocks a bit: 115227 baud
	.STACK    (FW_WORDS * 4)
) soc (
	.clk          (clk_sys),
	.reset        (reset),
	.io_uio       (),
	.io_fpga      (),
	.io_osd       (io_osd),
	.io_strobe    (io_strobe),
	.io_din       (io_din),
	.io_dout      (16'd0),
	.io_wait      (1'b0),
	.kbd_mouse_data(), .kbd_mouse_type(), .kbd_mouse_level(), .mouse_buttons(),
	.sd_cs_n      (soc_sd_cs_n),
	.sd_card      (soc_sd_card),
	.sd_flash     (soc_flash),
	.sd_sclk      (sd_sclk),
	.sd_mosi      (sd_mosi),
	.sd_miso      (sd_miso),
	.ps2_clk_in   (ps2_clk_in),
	.ps2_dat_in   (ps2_dat_in),
	.ps2_clk_low  (ps2_clk_low),
	.ps2_dat_low  (ps2_dat_low),
	.keyb_matrix  (keyb_matrix),
	.joy_l        (joy_l),
	.joy_r        (joy_r),
	.buttons      (btn_s2),
	.uart_tx      (soc_uart_tx),
	.fdd_led      (1'b0),
	.aga_build    (1'b0),
	.post_code    (post_code),
	.trap         (),
	.misc         (misc),
	.tst_req_t    (tst_req_t),
	.tst_ack_t    (tst_ack_t),
	.tst_addr     (tst_addr),
	.tst_fast     (),
	.tst_we       (tst_we),
	.tst_wdata    (tst_wdata),
	.tst_rdata    (tst_rdata),
	.ak_cs(), .ak_wr(), .ak_rd(), .ak_din(), .ak_dout(16'd0), .ak_status(7'd0),
	.cdda_wr(), .cdda_din(), .cdda_flush(cr_flush), .cdda_dmode(cr_dmode), .cdda_grant(cr_grant),
	.ring_stat(ring_stat), .ring_rd(ring_rd),
	.joy_raw      ({ext_r[5], ext_l[5], ext_r[4:0], joy_r, ext_l[4:0], joy_l}),
	.joy_mask     (kpad),
	.video_cfg    (video_cfg),
	.core_cfg     (core_cfg),
	.pad_map      (cart_cfg_h),
	.btn_map      (btn_map),
	.msu_cmd      (), .msu_cmd_t (), .msu_aw (), .msu_aw_t (),
	.msu_r0       (32'd0), .msu_r1 (32'd0), .msu_r2 (32'd0),
	.core_status  (vid_dbg1),
	.core_status2 ({rcart_dirty, vid_dbg2[30:0]}),
	.cd_dat_wr    (), .cd_dat(), .cd_stat_wr(), .cd_stat(),
	.cd_comm      (96'd0),
	.cd_comm_send (1'b0),
	.cd_dout      (80'd0),
	.cd_dout_send (1'b0),
	.cd_dat_req   (1'b0),
	.cd_reset     (1'b0),
	.brm_a        (hbrm_a),
	.brm_we       (hbrm_we),
	.brm_wd       (hbrm_wd),
	.brm_q        (hbrm_q),
	.brm_dirty    (brm_dirty | rcart_dirty),
	.brm_dirty_clr(brm_dirty_clr),
	.cdc_wr       (cdc_wr),
	.cdc_kind     (cdc_kind),
	.cdc_d        (cdc_d),
	.cdc_sos      (cdc_sos),
	.cdd_comm     (cdd_comm),
	.cdd_send     (cdd_send),
	.mcd_rst_n    (mcd_rst_n),
	.cdda_ready   (cdda_ready),
	.cdd_stat     (cdd_stat),
	.cdd_dm       (cdd_dm),
	.cdd_rec      (cdd_rec),
	.pi_rx        (pi_rx),
	.pi_tx        (pi_tx),
	.pi_rts       (pi_rts)
);

next_keyb keyb (.clk(clk_sys), .row_n(keyb_row_n), .col_n(keyb_col_n), .matrix(keyb_matrix));

wire md_en = core_cfg[21];
next_joystick #(.SLOT(107621), .STEP(645), .MID(571)) joy   // 2 ms, 12 us at 53.8112 MHz
(
	.clk  (clk_sys),
	.p1(joy_pins[0]), .p2(joy_pins[1]), .p3(joy_pins[2]), .p4(joy_pins[3]), .p6(joy_pins[4]), .p9(joy_pins[5]),
	.md_en(md_en),
	.sel  (joy_sel),
	.p7   (joy_p7),
	.joy_l(joy_l),
	.joy_r(joy_r),
	.ext_l(ext_l),
	.ext_r(ext_r)
);
assign uart_tx = md_en ? joy_p7 : soc_uart_tx;

// ------------------------------------------------------------------ settings
reg [31:0] cfg = 0;
`ifdef SIM_CFG
always @(posedge clk_sys) cfg <= `SIM_CFG;      // (simulation: the console run without the firmware)
`else
always @(posedge clk_sys) cfg <= core_cfg;
`endif
wire run   = cfg[16];
wire cold  = cfg[17];
wire pal   = cfg[18];
wire pads_off = cfg[19];
wire swap  = cfg[20];
wire export_ = cfg[22];
wire j3but = cfg[23];
reg [23:0] cart_cfg = 0;
`ifdef SIM_CART
always @(posedge clk_sys) cart_cfg <= `SIM_CART;
`else
always @(posedge clk_sys) cart_cfg <= cart_cfg_h;
`endif
wire        cart_mode = cart_cfg[23];
// 0.60: a cartridge's save RAM (the header's "RA"): [22] it has one, [21] the
// ROM is 2 MB or less, so it is always at 200000; else it is there while
// 0xA130F1's bit 0 is set (the game switches it, as on bigger cartridges).
// 64 KB of address, a word to each word, kept at SRAM W_SRM (the top of the
// PRG-RAM: a cartridge runs without the Mega CD's programs)
reg         srm_bank = 0;
reg         time_d = 1;
wire        srm_en = cart_mode & cart_cfg[22] & (cart_cfg[21] | srm_bank);
wire  [8:0] cart_mask = cart_cfg[8:0];

reg  [3:0] run_s = 0;
always @(posedge clk_sys) run_s <= {run_s[2:0], run & ~reset};
wire       rst_n = run_s[3];

// ------------------------------------------------------------------ pads
// Next sticks: joy = {fire2 (C), fire1 (B), up, down, left, right}; Mega
// Drive extras ext = {mode, start, A, X, Y, Z}.  MiSTer's order:
// [0] R [1] L [2] D [3] U [4] A [5] B [6] C [7] Start [8] Mode [9] X [10] Y [11] Z
function [11:0] md_pad(input [5:0] j, input [5:0] e);
	md_pad = {e[0], e[1], e[2], e[5], e[4], j[4], j[5], e[3], j[3], j[2], j[1], j[0]};
endfunction
// 0.67: each Mega Drive button from the pad button btn_map names (the
// menu's Controls > Remap buttons); the reset map is md_pad's wiring:
// physical {e, j} -> R L D U A(e3) B(j5) C(j4) Start(e4) Mode(e5) X(e2) Y(e1) Z(e0)
function [11:0] remap(input [11:0] ph, input [47:0] m);
	integer o;
	for (o = 0; o < 12; o = o + 1) remap[o] = m[o*4 +: 4] < 4'd12 ? ph[m[o*4 +: 4]] : 1'b0;
endfunction
// the keyboard pad: Mega Drive order from the firmware (0.67; it was SNES order)
wire [11:0] kmd = kpad[11:0];
wire [11:0] pad1 = pads_off ? 12'd0 : remap(swap ? {ext_l, joy_l} : {ext_r, joy_r}, btn_map) | kmd;   // player 1: the right port
wire [11:0] pad2 = pads_off ? 12'd0 : remap(swap ? {ext_r, joy_r} : {ext_l, joy_l}, btn_map);

// ------------------------------------------------------------------ the Mega Drive
wire [23:1] GEN_VA;
wire [15:0] GEN_VDI, GEN_VDO;
wire        GEN_RNW, GEN_LDS_N, GEN_UDS_N, GEN_AS_N, GEN_DTACK_N, GEN_ASEL_N, GEN_VCLK_CE;
wire        GEN_CE0_N, GEN_RAS2_N, EXT_ROM_N, EXT_FDC_N, GEN_WRL_N, GEN_WRH_N, GEN_OE_N;
wire        GEN_RAM_CE_N;
wire        gen_time_n;               // (0.60) an access to A130xx (the cartridge's register)
wire [15:0] GEN_AUDL, GEN_AUDR;
wire        GEN_CE;
wire  [1:0] resolution;
wire        md_busy;                  // SRAM port: the Mega Drive's bus
reg  [15:0] md_do = 0;                // its read data
reg  [15:0] md_do_r = 0;
reg  [15:0] mcd_mix_l = 0, mcd_mix_r = 0;

wire [15:0] MCD_DO;
wire        MCD_DTACK_N;

gen gen
(
	.RESET_N   (rst_n),
	.MCLK      (clk_sys),

	.VA        (GEN_VA),
	.VDI       (GEN_VDI),
	.VDO       (GEN_VDO),
	.RNW       (GEN_RNW),
	.LDS_N     (GEN_LDS_N),
	.UDS_N     (GEN_UDS_N),
	.AS_N      (GEN_AS_N),
	.DTACK_N   (GEN_DTACK_N),
	.ASEL_N    (GEN_ASEL_N),
	.VCLK_CE   (GEN_VCLK_CE),
	.CE0_N     (GEN_CE0_N),
	.RAS2_N    (GEN_RAS2_N),
	.ROM_N     (EXT_ROM_N),
	.FDC_N     (EXT_FDC_N),
	.CART_N    (CART_CART_N),         // a cartridge: the console boots it, else the CD
	.DISK_N    (1'b0),                // the Mega CD is there
	.WRL_N     (GEN_WRL_N),
	.WRH_N     (GEN_WRH_N),
	.OE_N      (GEN_OE_N),

	.TIME_N    (gen_time_n),
	.TIME_DI   (16'hFFFF),

	.LOADING   (cold & ~rst_n),       // clears the video RAM
	.EXPORT    (export_),
	.PAL       (pal),

	.EXT_SL    (16'd0),
	.EXT_SR    (16'd0),
	.EXT_EN    (1'b0),

	.DAC_LDATA (GEN_AUDL),
	.DAC_RDATA (GEN_AUDR),
	.DAC_CE    (GEN_CE),

	.RED       (vid_r),
	.GREEN     (vid_g),
	.BLUE      (vid_b),
	.VS        (vid_vs),
	.HS        (vid_hs),
	.HBL       (vid_hbl),
	.VBL       (vid_vbl),
	.BORDER    (video_cfg[7]),
	.CRAM_DOTS (cfg[26]),
	.CE_PIX    (vid_ce),
	.FIELD     (),
	.INTERLACE (),
	.RESOLUTION(resolution),
	.EN_BGA    (1'b1),
	.EN_BGB    (1'b1),
	.EN_SPR    (1'b1),

	.J3BUT     (j3but),
	.JOY_1     (pad1),
	.JOY_2     (pad2),
	.JOY_3     (12'd0),
	.JOY_4     (12'd0),
	.JOY_5     (12'd0),
	.MULTITAP  (3'd0),

	.MOUSE     (25'd0),
	.MOUSE_OPT (3'd0),

	.GUN_OPT   (1'b0),
	.GUN_TYPE  (1'b0),
	.GUN_SENSOR(1'b0),
	.GUN_A     (1'b0),
	.GUN_B     (1'b0),
	.GUN_C     (1'b0),
	.GUN_START (1'b0),

	.SERJOYSTICK_IN (8'hFF),
	.SERJOYSTICK_OUT(),
	.SER_OPT   (2'd0),

	.ENABLE_FM (1'b1),
	.ENABLE_PSG(1'b1),
	.EN_HIFI_PCM(1'b0),
	.LADDER    (~cfg[25]),
	.LPF_MODE  (2'd0),
	.OBJ_LIMIT_HIGH(cfg[24]),

	.RAM_CE_N  (GEN_RAM_CE_N),
	.RAM_RDY   (~md_busy),
	.RFS       (),
	.RFS_RDY   (1'b1),

	.TRANSP_DETECT(),

	.GG_RESET  (1'b0),
	.GG_EN     (1'b0),
	.GG_CODE   (129'd0),
	.GG_AVAILABLE(),
	.DBG_M68K_A(),
	.DBG_MBUS_A()
);
assign vid_h40 = resolution[0];
assign vid_v30 = resolution[1];

// the work RAM's data is the one kept when the access ends (as MegaCD.sv)
reg md_busy_d = 0;
always @(posedge clk_sys) begin
	md_busy_d <= md_busy;
	if (md_busy_d & ~md_busy) md_do_r <= md_do;
end
assign GEN_VDI     = !GEN_RAM_CE_N ? md_do_r : !CART_DTACK_N ? CART_DO : MCD_DO;
assign GEN_DTACK_N = MCD_DTACK_N & CART_DTACK_N;

// ------------------------------------------------------------------ the cartridge slot
// MiSTer's CART: a Mega Drive cartridge's ROM (cart_mode), else the place
// of the Mega CD's backup RAM cartridge (0.12: 128 KB when cfg[27], a byte
// in the low half of each word from SRAM 0x100000; the firmware keeps it in
// a file).  No mappers and no game cartridge save RAM (as MiSTer's core).
wire [15:0] CART_DO;
wire        CART_DTACK_N, CART_CART_N, CART_ROM_CE_N, CART_RAM_CE_N;
wire [21:1] CART_VA = GEN_VA[21:1] & {cart_mask, 12'hFFF};
CART CART
(
	.RST_N    (rst_n),
	.CLK      (clk_sys),
	.ENABLE   (1'b1),
	.ROM_MODE (cart_mode),
	.SRAM_EN  (srm_en),
	.RAM_ID   ((cfg[27] & ~cart_mode) ? 8'd4 : 8'd255),   // 4: 128 KB (0.12)
	.VA       (GEN_VA),
	.VDI      (GEN_VDO),
	.VDO      (CART_DO),
	.AS_N     (GEN_AS_N),
	.RNW      (GEN_RNW),
	.LDS_N    (GEN_LDS_N),
	.UDS_N    (GEN_UDS_N),
	.DTACK_N  (CART_DTACK_N),
	.ASEL_N   (GEN_ASEL_N),
	.VCLK_CE  (GEN_VCLK_CE),
	.CE0_N    (GEN_CE0_N),
	.CART_N   (CART_CART_N),
	.ROM_CE_N (CART_ROM_CE_N),
	.ROM_DI   (md_do),
	.ROM_RDY  (~md_busy),
	.RAM_CE_N (CART_RAM_CE_N),
	.RAM_DI   (md_do),
	.RAM_RDY  (~md_busy)
);

// ------------------------------------------------------------------ the Mega CD
wire [17:0] PRG_A;
wire [15:0] PRG_DO;
wire        PRG_OE_N, PRG_WRL_N, PRG_WRH_N;
wire        prg_busy;
reg  [15:0] prg_do = 0;
wire        MCD_ROM_CE_N;

wire [13:1] BRAM_A;
wire  [7:0] BRAM_DO;
reg   [7:0] BRAM_DI = 0;
wire        BRAM_WE;

wire [15:0] WR0_A, WR1_A, WR0_DO, WR1_DO;
wire        WR0_WE, WR1_WE, WR0_REQ, WR1_REQ;
reg         wr0_ack = 0, wr1_ack = 0;
reg  [15:0] wr_q = 0;

wire [15:0] PCM_AA, PCM_AB;
wire  [7:0] PCM_DA;
wire        PCM_WEA, PCM_RDA;
reg   [7:0] pcm_qa = 0, pcm_qb = 0;
wire        pcm_rdy;

wire [15:0] MCD_PCM_SL, MCD_PCM_SR, MCD_CDDA_SL, MCD_CDDA_SR;

// (simulation: the drive played by the host program instead, fw/mcd.c
// compiled for the PC; see the testbench)
`ifdef SIM_EXT_CDD
wire [39:0] cdd_stat_m = tb.h_stat;
wire        cdd_rec_m = tb.h_rec, cdd_dm_m = tb.h_dm, cdc_wr_m = tb.h_cdc_wr;
wire  [1:0] cdc_kind_m = tb.h_cdc_kind;
wire [15:0] cdc_d_m = tb.h_cdc_d;
wire        cdc_sos_m = 1'b1;
`ifdef SIM_RINGTEST
wire        cr_dmode_m = tb.h_dmode, cr_grant_m = tb.h_grant;
`else
wire        cr_dmode_m = cr_dmode, cr_grant_m = cr_grant;
`endif
`else
wire [39:0] cdd_stat_m = cdd_stat;
wire        cdd_rec_m = cdd_rec, cdd_dm_m = cdd_dm, cdc_wr_m = cdc_wr;
wire  [1:0] cdc_kind_m = cdc_kind;
wire [15:0] cdc_d_m = cdc_d;
wire        cdc_sos_m = cdc_sos;
wire        cr_dmode_m = cr_dmode, cr_grant_m = cr_grant;
`endif
// ---- 0.44: CD audio through a ring in the SRAM
// The MCD's CD audio FIFO holds 3.5 sectors (8 KB, all its block RAMs
// allow); a .chd's sector late by more than that (~47 ms) was a skip.  So
// CD audio words (CDC kind 2) go first into a ring of 64K words (~55
// sectors, ~0.74 s; 0.44: 16K, too few to ride out the Pi's 300 ms wait for
// a lost piece of the file) in the SRAM, at the top of the cartridge's space
// (a disc plays with no cartridge), and from it into the MCD's FIFO whenever
// that has room for a sector.  The firmware's "room" is the ring's.  A
// flush (the drive's stop, seek, play, pause...: fw/mcd.c) empties it, so
// no old audio plays on; words keep their left / right order through it.
// 0.48: a .chd's data sectors too (cr_dmode): they are asked for ahead and
// wait here, and the drive's tick lets one sector out into the CD
// controller (cr_grant), so one late from the Pi no longer holds up video
// streamed from the disc.  After a flush, words are taken from a sector's
// first (cdc_sos) on, so the ring holds whole sectors only.
localparam [20:0] W_CDDA = 21'h1F0000;   // (0.46: 64K words, was 16K at 1FC000)
reg  [15:0] ci_d [0:15];               // words in, waiting for the SRAM
reg   [3:0] ci_wp = 0, ci_rp = 0;
wire        ci_empty = ci_wp == ci_rp;
reg         cdc_wr_d = 0;
wire        cd_word = cdc_wr_m & !cdc_wr_d & (cdc_kind_m == 2'd2 || (cdc_kind_m == 2'd1 && cr_dmode_m));
reg         wait_sos = 1;              // flushed: words dropped until a sector's first
reg  [11:0] cr_cred = 0;               // (data) words granted, still to let out
reg   [3:0] co_t = 0;
reg         co_dm = 0;                 // (0.49) where the pair going out goes: 1 the CD controller
reg         fl_pend = 0;               // (0.49) a flush waiting for a data sector to finish going out
wire        dm_busy = co_dm && (co_st != 3'd0 || (cr_cred != 12'd0 && cr_cnt >= 17'd2));
reg  [15:0] cr_wp = 0, cr_rp = 0;
reg  [16:0] cr_cnt = 0;                // words in the ring
assign ring_stat = {w_max, p_max, 1'b0, cr_cnt};
reg         cw_req = 0;                // the arbiter: a word to write (ci), a pair to read
reg         crd_req = 0;
reg         crd_i = 0;                 // words of the pair asked for
reg  [15:0] crd_l = 0, crd_r = 0;
reg   [1:0] crd_n = 0;                 // words of the pair read
reg   [2:0] co_st = 0;                 // out: 0 idle, 1 read pair, 2..5 strobe L / gap / R / gap (8 clocks each: the CD controller samples on its clock enable)
reg  [15:0] cr_word = 0;               // to the MCD's CD audio (its own data port: rtl/MCD/MCD.vhd)
reg         cr_strobe = 0;
assign cdda_ready = (cr_cnt + 17'd16) <= (17'd65536 - 17'd2352);   // (0.52: room for two: the firmware has two asked for at once)
wire  [3:0] ci_n = ci_wp - ci_rp;

MCD MCD
(
	.RST_N       (rst_n),
	.CLK         (clk_sys),
	.ENABLE      (1'b1),
	.MCD_RST_N   (mcd_rst_n),
	.PALSW       (pal),

	.EXT_VA      (GEN_VA[17:1]),
	.EXT_VDI     (GEN_VDO),
	.EXT_VDO     (MCD_DO),
	.EXT_AS_N    (GEN_AS_N),
	.EXT_RNW     (GEN_RNW),
	.EXT_LDS_N   (GEN_LDS_N),
	.EXT_UDS_N   (GEN_UDS_N),
	.EXT_DTACK_N (MCD_DTACK_N),
	.EXT_ASEL_N  (GEN_ASEL_N),
	.EXT_VCLK_CE (GEN_VCLK_CE),
	.EXT_RAS2_N  (GEN_RAS2_N),
	.EXT_ROM_N   (EXT_ROM_N),
	.EXT_FDC_N   (EXT_FDC_N),

	.PRG_A       (PRG_A),
	.PRG_DI      (prg_do),
	.PRG_DO      (PRG_DO),
	.PRG_WRL_N   (PRG_WRL_N),
	.PRG_WRH_N   (PRG_WRH_N),
	.PRG_OE_N    (PRG_OE_N),
	.PRG_RFS     (),
	.PRG_RDY     (~prg_busy),

	.ROM_DI      (md_do),
	.ROM_CE_N    (MCD_ROM_CE_N),
	.ROM_RDY     (~md_busy),

	.WRAM0_A     (WR0_A),
	.WRAM0_DI    (wr_q),
	.WRAM0_DO    (WR0_DO),
	.WRAM0_WE    (WR0_WE),
	.WRAM0_REQ   (WR0_REQ),
	.WRAM0_ACK   (wr0_ack),
	.WRAM1_A     (WR1_A),
	.WRAM1_DI    (wr_q),
	.WRAM1_DO    (WR1_DO),
	.WRAM1_WE    (WR1_WE),
	.WRAM1_REQ   (WR1_REQ),
	.WRAM1_ACK   (wr1_ack),

	.PCMRAM_A_A  (PCM_AA),
	.PCMRAM_D_A  (PCM_DA),
	.PCMRAM_WE_A (PCM_WEA),
	.PCMRAM_RD_A (PCM_RDA),
	.PCMRAM_Q_A  (pcm_qa),
	.PCMRAM_RDY  (pcm_rdy),
	.PCMRAM_A_B  (PCM_AB),
	.PCMRAM_Q_B  (pcm_qb),

	.BRAM_A      (BRAM_A),
	.BRAM_DI     (BRAM_DI),
	.BRAM_DO     (BRAM_DO),
	.BRAM_WE     (BRAM_WE),

	.CDD_STAT    (cdd_stat_m),
	.CDD_COMM    (cdd_comm),
	.CDD_SEND    (cdd_send),
	.CDD_REC     (cdd_rec_m),
	.CDD_DM      (cdd_dm_m),

	.CDC_DATA    (co_dm ? cr_word : cdc_d_m),
	.CDDA_DATA   (cr_word),
	.CDC_DAT_WR  (co_dm ? cr_strobe : cdc_wr_m & (cdc_kind_m == 2'd1 || cdc_kind_m == 2'd2)),
	.CDC_SC_WR   (cdc_wr_m & (cdc_kind_m == 2'd3)),
	.CDC_CDDA_WR (cr_strobe & !co_dm),
	.CDDA_WR_READY(mcd_cdda_ready),

	.PCM_SL      (MCD_PCM_SL),
	.PCM_SR      (MCD_PCM_SR),
	.CDDA_SL     (MCD_CDDA_SL),
	.CDDA_SR     (MCD_CDDA_SR),

	.LED_RED     (),
	.LED_GREEN   (),

	.GG_RESET    (1'b0),
	.GG_EN       (1'b0),
	.GG_CODE     (129'd0),
	.GG_AVAILABLE(),
	.DBG_S68K_A  ()
);

// ------------------------------------------------------------------ backup RAM (8 KB, block RAM)
// the console's port and the control CPU's (to and from <game>.brm)
reg [7:0] brm [0:8191];
always @(posedge clk_sys) begin
	if (BRAM_WE) brm[BRAM_A] <= BRAM_DO;
	BRAM_DI <= brm[BRAM_A];
	if (brm_dirty_clr) brm_dirty <= 0;
	if (BRAM_WE) brm_dirty <= 1;
end
reg [7:0] hbrm_q_r = 0;
always @(posedge clk_sys) begin
	if (hbrm_we) brm[hbrm_a] <= hbrm_wd;
	hbrm_q_r <= brm[hbrm_a];
end
assign hbrm_q = hbrm_q_r;

// ------------------------------------------------------------------ SRAM
// One access at a time: 3 clocks a read (address and OE, the data taken two
// clocks later: 37 ns), 4 a write (WE low for one clock, 18.6 ns).
// Its users, each answered as MiSTer's memory answers it:
//   MD   the Mega Drive's bus: work RAM, and the BIOS for the main CPU (and
//        the gate array's reads of it); a request is the rise of the read or
//        write strobe, busy from when it is taken until its data is there
//        (MiSTer's sdram.sv port 1)
//   PRG  the sub CPU's PRG-RAM, the same way (port 0)
//   W0 W1 the word RAM banks: request held until ack, data with the ack
//   PA   the PCM RAM writes (each rise of the write strobe, queued) and the
//        sub CPU's reads of it (the byte is kept with its address)
//   PB   the PCM sound's reads: the byte at its address, fetched again
//        whenever that changes
//   HOST the control CPU's port (loading the BIOS, clearing the RAMs)
// Fixed priority: the PCM's few, time-critical accesses first, then the
// Mega Drive's bus, the sub CPU, the word RAM, the control CPU.
localparam [20:0] W_BIOS = 21'h000000, W_WORK = 21'h010000, W_PCM = 21'h018000, W_WR0 = 21'h020000,
                  W_WR1  = 21'h030000, W_PRG  = 21'h040000, W_CART = 21'h080000,
                  W_SRM  = 21'h078000;   // (0.60) a cartridge's save RAM: the PRG-RAM's last 64 KB

// the request edges (sdram.sv's scheme: a strobe that rose and is not yet taken)
wire md_rd  = (~GEN_RAM_CE_N | ~MCD_ROM_CE_N | ~CART_ROM_CE_N | ~CART_RAM_CE_N) & ~GEN_OE_N;
wire md_wrl = (~GEN_RAM_CE_N | ~CART_RAM_CE_N) & ~GEN_WRL_N;
wire md_wrh = (~GEN_RAM_CE_N | ~CART_RAM_CE_N) & ~GEN_WRH_N;
wire md_any = md_rd | md_wrl | md_wrh;
reg  md_taken = 0, md_bsy = 0;
wire md_req = md_any & ~md_taken & rst_n;
assign md_busy = md_bsy;

wire prg_rd = ~PRG_OE_N;
wire prg_any = prg_rd | ~PRG_WRL_N | ~PRG_WRH_N;
reg  prg_taken = 0, prg_bsy = 0;
wire prg_req = prg_any & ~prg_taken & rst_n;
assign prg_busy = prg_bsy;

// PCM RAM writes: each rise of the strobe, into a 4-deep queue
reg  [1:0] pq_wp = 0, pq_rp = 0;
reg [15:0] pq_a [0:3];
reg  [7:0] pq_d [0:3];
reg        pcm_wea_d = 0;
wire       pq_empty = pq_wp == pq_rp;
// the sub CPU's read: valid when held for its address and not written since
reg [15:0] pa_tag = 0;
reg        pa_valid = 0;
reg  [3:0] pa_age = 0;          // clocks since the byte came (Q_A settles into the PCM's DO)
wire       pa_hit = pa_valid && pa_tag == PCM_AA;
assign pcm_rdy = pa_hit && pa_age == 4'd15;
wire       pa_req = PCM_RDA & ~pa_hit & rst_n;
// the sound's read
reg [15:0] pb_tag = 0;
reg        pb_valid = 0;
// (0.9: none of the console's requests while it is held.  0.8 cleared
// pb_valid every clock of the hold, so the sound's read was asked for
// without end, ahead of the control CPU's port: the firmware waited for
// its first SRAM write for ever, and nothing came up, not even the menu.)
wire       pb_req = ~(pb_valid && pb_tag == PCM_AB) & rst_n;

reg  [1:0] tst_s = 0;
reg        tst_busy = 0;
reg        rcart_dirty = 0;      // the backup RAM cartridge was written (cleared with the backup RAM's flag)

localparam C_MD = 0, C_PRG = 1, C_W0 = 2, C_W1 = 3, C_PAW = 4, C_PAR = 5, C_PB = 6, C_HOST = 7, C_CW = 8, C_CR = 9;
localparam S_IDLE = 0, S_RD1 = 1, S_RD2 = 2, S_WR1 = 3, S_WR2 = 4, S_WR3 = 5;
reg  [3:0] who = 0;
reg  [2:0] st = S_IDLE;
reg        sel_hi = 0;
reg [15:0] acc_tag = 0;

always @(posedge clk_sys) begin
	wr0_ack <= 0;
	wr1_ack <= 0;
	if (brm_dirty_clr) rcart_dirty <= 0;
	// (0.60) 0xA130F1 written: bit 0, the save RAM in place of the ROM at 200000
	time_d <= gen_time_n;
	if (!gen_time_n && time_d && !GEN_RNW && !GEN_LDS_N && GEN_VA[7:1] == 7'h78) srm_bank <= GEN_VDO[0];
	if (!rst_n) srm_bank <= 0;
	tst_s <= {tst_s[0], tst_req_t};
	if (tst_s[1] ^ tst_s[0]) tst_busy <= 1;

	// (0.51) the word RAMs' waits and the PCM's share of the SRAM, for the menu's readout
	m_win <= m_win + 20'd1;
	m_wc <= m_wc + ((WR0_REQ && !wr0_ack) || (WR1_REQ && !wr1_ack) ? 20'd1 : 20'd0);
	m_pc <= m_pc + (st != S_IDLE && (who == C_PAW || who == C_PAR || who == C_PB) ? 20'd1 : 20'd0);
	if (ring_rd) begin w_max <= 0; p_max <= 0; end
	if (&m_win) begin
		m_wc <= 0; m_pc <= 0;
		if (!ring_rd && m_wc[19:13] > w_max) w_max <= m_wc[19:13];
		if (!ring_rd && m_pc[19:13] > p_max) p_max <= m_pc[19:13];
	end
	// (0.44) the CD audio ring: words in
	cdc_wr_d <= cdc_wr_m;
	if (cd_word && (!wait_sos || cdc_sos_m)) begin
		wait_sos <= 0;
		if (ci_n != 4'd15) begin ci_d[ci_wp] <= cdc_d_m; ci_wp <= ci_wp + 4'd1; end
	end
	if (cr_grant_m) cr_cred <= cr_cred + 12'd1176;
	// and out, a pair at a time, into the MCD's FIFO when it has a sector's room
	cr_strobe <= 0;
	case (co_st)
	3'd0: begin
		if (!(fl_pend && dm_busy)) co_dm <= cr_dmode_m;
		if (cr_cnt >= 17'd2 && (co_dm ? cr_cred != 12'd0 : mcd_cdda_ready && !cr_dmode_m)) begin
			crd_req <= 1; crd_i <= 0; crd_n <= 0; co_st <= 3'd1;
			if (co_dm) cr_cred <= cr_cred - 12'd2 + (cr_grant_m ? 12'd1176 : 12'd0);
		end
	end
	3'd1: if (crd_n == 2'd2) begin cr_word <= crd_l; co_st <= 3'd2; co_t <= 0; end
	default: begin
		// 2 L high, 3 low, 4 R high, 5 low: 8 clocks each
		co_t <= co_t + 4'd1;
		cr_strobe <= !co_st[0] && !co_t[3];
		if (co_t[3]) begin
			co_t <= 0;
			if (co_st == 3'd3) cr_word <= crd_r;
			co_st <= co_st == 3'd5 ? 3'd0 : co_st + 3'd1;
		end
	end
	endcase

	// the strobes' ends release their "taken"
	if (!md_any)  md_taken  <= 0;
	if (!prg_any) prg_taken <= 0;

	// the PCM write queue
	pcm_wea_d <= PCM_WEA;
	if (PCM_WEA && !pcm_wea_d && rst_n) begin
		pq_a[pq_wp] <= PCM_AA; pq_d[pq_wp] <= PCM_DA;
		pq_wp <= pq_wp + 2'd1;
		if (pa_tag == PCM_AA) pa_valid <= 0;
		if (pb_tag == PCM_AA) pb_valid <= 0;
	end
	if (pa_hit && pa_age != 4'd15) pa_age <= pa_age + 4'd1;

	// (as SNESNext's: a read sets the address and OE and takes the data two
	// clocks later; a write sets address and data, then WE low for a clock,
	// then high with the data held a clock more)
	case (st)
	S_IDLE: begin
		sram_oe_n <= 1; sram_we_n <= 1; sram_dout_en <= 0;
		sram_ub_n <= 0; sram_lb_n <= 0;
		if (!pq_empty) begin
			who <= C_PAW;
			sram_a <= W_PCM + pq_a[pq_rp][15:1];
			sram_dout <= {pq_d[pq_rp], pq_d[pq_rp]};
			sram_ub_n <= ~pq_a[pq_rp][0]; sram_lb_n <= pq_a[pq_rp][0];
			sram_dout_en <= 1;
			pq_rp <= pq_rp + 2'd1;
			st <= S_WR1;
		end
		else if (pb_req) begin
			who <= C_PB; acc_tag <= PCM_AB; sel_hi <= PCM_AB[0];
			sram_a <= W_PCM + PCM_AB[15:1]; sram_oe_n <= 0; st <= S_RD1;
		end
		else if (pa_req) begin
			who <= C_PAR; acc_tag <= PCM_AA; sel_hi <= PCM_AA[0];
			sram_a <= W_PCM + PCM_AA[15:1]; sram_oe_n <= 0; st <= S_RD1;
		end
		else if (md_req) begin
			who <= C_MD; md_taken <= 1; md_bsy <= 1;
			sram_a <= !GEN_RAM_CE_N  ? W_WORK + GEN_VA[15:1] :
			          !CART_ROM_CE_N ? W_CART + CART_VA :
			          !CART_RAM_CE_N ? (cart_mode ? W_SRM + {6'd0, GEN_VA[15:1]} : W_CART + GEN_VA[17:1]) :   // a cartridge's save RAM (0.60), the backup RAM cartridge
			                           W_BIOS + GEN_VA[16:1];
			if (md_rd) begin sram_oe_n <= 0; st <= S_RD1; end
			else begin
				sram_dout <= GEN_VDO; sram_dout_en <= 1;
				sram_ub_n <= ~md_wrh; sram_lb_n <= ~md_wrl;
				if (!CART_RAM_CE_N) rcart_dirty <= 1;
				st <= S_WR1;
			end
		end
		else if (prg_req) begin
			who <= C_PRG; prg_taken <= 1; prg_bsy <= 1;
			sram_a <= W_PRG + PRG_A;
			if (prg_rd) begin sram_oe_n <= 0; st <= S_RD1; end
			else begin
				sram_dout <= PRG_DO; sram_dout_en <= 1;
				sram_ub_n <= PRG_WRH_N; sram_lb_n <= PRG_WRL_N;
				st <= S_WR1;
			end
		end
		else if (ci_n[3]) begin
			// (0.44) a CD audio word into the ring (0.49: before the word RAMs only
			// when 8 wait, else after them: the ASIC's scaling needs them)
			who <= C_CW;
			sram_a <= W_CDDA + {5'd0, cr_wp};
			sram_dout <= ci_d[ci_rp]; sram_dout_en <= 1;
			ci_rp <= ci_rp + 4'd1; cr_wp <= cr_wp + 16'd1; cr_cnt <= cr_cnt + 17'd1;
			st <= S_WR1;
		end
		else if (WR0_REQ && !wr0_ack && rst_n) begin
			who <= C_W0;
			sram_a <= W_WR0 + WR0_A;
			if (!WR0_WE) begin sram_oe_n <= 0; st <= S_RD1; end
			else begin sram_dout <= WR0_DO; sram_dout_en <= 1; st <= S_WR1; end
		end
		else if (WR1_REQ && !wr1_ack && rst_n) begin
			who <= C_W1;
			sram_a <= W_WR1 + WR1_A;
			if (!WR1_WE) begin sram_oe_n <= 0; st <= S_RD1; end
			else begin sram_dout <= WR1_DO; sram_dout_en <= 1; st <= S_WR1; end
		end
		else if (!ci_empty) begin
			// (0.44) a CD audio word into the ring
			who <= C_CW;
			sram_a <= W_CDDA + {5'd0, cr_wp};
			sram_dout <= ci_d[ci_rp]; sram_dout_en <= 1;
			ci_rp <= ci_rp + 4'd1; cr_wp <= cr_wp + 16'd1; cr_cnt <= cr_cnt + 17'd1;
			st <= S_WR1;
		end
		else if (crd_req) begin
			// (0.44) a word of the pair going out
			who <= C_CR;
			sram_a <= W_CDDA + {5'd0, cr_rp}; sram_oe_n <= 0;
			cr_rp <= cr_rp + 16'd1; cr_cnt <= cr_cnt - 17'd1;
			crd_i <= 1; if (crd_i) crd_req <= 0;
			st <= S_RD1;
		end
		else if (tst_busy) begin
			who <= C_HOST;
			sram_a <= tst_addr[21:1];
			if (!tst_we) begin sram_oe_n <= 0; st <= S_RD1; end
			else begin sram_dout <= tst_wdata; sram_dout_en <= 1; st <= S_WR1; end
		end
	end
	S_RD1: st <= S_RD2;
	S_RD2: begin
		st <= S_IDLE;
		sram_oe_n <= 1;
		case (who)
			C_MD:   begin md_do <= sram_din; md_bsy <= 0; end
			C_PRG:  begin prg_do <= sram_din; prg_bsy <= 0; end
			C_W0:   begin wr_q <= sram_din; wr0_ack <= 1; end
			C_W1:   begin wr_q <= sram_din; wr1_ack <= 1; end
			C_PB:   begin pcm_qb <= sel_hi ? sram_din[15:8] : sram_din[7:0]; pb_tag <= acc_tag; pb_valid <= 1; end
			C_PAR:  begin pcm_qa <= sel_hi ? sram_din[15:8] : sram_din[7:0]; pa_tag <= acc_tag; pa_valid <= 1; pa_age <= 0; end
			C_CR:   begin if (crd_n == 2'd0) crd_l <= sram_din; else crd_r <= sram_din; crd_n <= crd_n + 2'd1; end
			default: begin tst_rdata <= sram_din; tst_busy <= 0; tst_ack_t <= tst_req_t; end
		endcase
	end
	S_WR1: begin sram_we_n <= 0; st <= S_WR2; end
	S_WR2: begin sram_we_n <= 1; st <= S_WR3; end
	S_WR3: begin
		sram_dout_en <= 0;
		st <= S_IDLE;
		case (who)
			C_MD:   md_bsy <= 0;
			C_PRG:  prg_bsy <= 0;
			C_W0:   wr0_ack <= 1;
			C_W1:   wr1_ack <= 1;
			C_HOST: begin tst_busy <= 0; tst_ack_t <= tst_req_t; end
			default: ;
		endcase
	end
	default: st <= S_IDLE;
	endcase
	if (!rst_n) begin md_bsy <= 0; prg_bsy <= 0; pb_valid <= 0; pa_valid <= 0; pq_rp <= pq_wp; end
	// (0.44) the ring emptied: the drive stopped, sought, paused... (or the
	// console is held); a pair being read is dropped, one going out finishes
	// (0.49: a data sector going out finishes first, or the CD controller
	// would count the next one's words from the middle of a sector; and a pair
	// goes out whole, or the CD audio's left / right would swap: 0.48's pop)
	if (cr_flush) begin wait_sos <= 1; fl_pend <= 1; end
	if (!rst_n || ((cr_flush || fl_pend) && !dm_busy)) begin
		cr_rp <= 0; cr_wp <= 0; cr_cnt <= 0; ci_rp <= 0; ci_wp <= 0;
		wait_sos <= 1; cr_cred <= 0; fl_pend <= 0;
		if (co_st == 3'd1) begin co_st <= 3'd0; crd_req <= 0; end
	end
end

// ------------------------------------------------------------------ audio
// MegaCD.sv's default mix: the Mega CD's PCM and CD audio at half each, then
// half of that with half of the Mega Drive's own
always @(posedge clk_sys) begin
	mcd_mix_l <= {MCD_PCM_SL[15], MCD_PCM_SL[15:1]} + {MCD_CDDA_SL[15], MCD_CDDA_SL[15:1]};
	mcd_mix_r <= {MCD_PCM_SR[15], MCD_PCM_SR[15:1]} + {MCD_CDDA_SR[15], MCD_CDDA_SR[15:1]};
end
reg [15:0] al = 0, ar = 0;
always @(posedge clk_sys) begin
	al <= {GEN_AUDL[15], GEN_AUDL[15:1]} + {mcd_mix_l[15], mcd_mix_l[15:1]};
	ar <= {GEN_AUDR[15], GEN_AUDR[15:1]} + {mcd_mix_r[15], mcd_mix_r[15:1]};
end

// options: a low-pass (cfg[29:28]: 0 off, 1 soft ~5 kHz, 2 Model 1-like
// ~3.6 kHz; one pole at 48 kHz) and a boost (cfg[31:30]: x1, x2, x4, saturating)
reg  signed [17:0] fl = 0, fr = 0;
wire signed [17:0] xl = {{2{al[15]}}, al}, xr = {{2{ar[15]}}, ar};
wire signed [17:0] dl = xl - fl, dr = xr - fr;
always @(posedge clk_sys) if (pcm_ce) begin
	if (cfg[29])      begin fl <= fl + (dl >>> 2) + (dl >>> 3); fr <= fr + (dr >>> 2) + (dr >>> 3); end
	else if (cfg[28]) begin fl <= fl + (dl >>> 1); fr <= fr + (dr >>> 1); end
	else begin fl <= xl; fr <= xr; end
end
wire signed [17:0] sl = (cfg[29:28] != 0) ? fl : xl;
wire signed [17:0] sr = (cfg[29:28] != 0) ? fr : xr;
function [15:0] boost(input signed [17:0] x, input [1:0] b);
	reg signed [19:0] y;
	begin
		y = b[1] ? {x, 2'b00} : b[0] ? {x[17], x, 1'b0} : {{2{x[17]}}, x};
		boost = (y > 20'sd32767) ? 16'h7FFF : (y < -20'sd32768) ? 16'h8000 : y[15:0];
	end
endfunction
reg [15:0] ol = 0, orr = 0;
always @(posedge clk_sys) begin ol <= boost(sl, cfg[31:30]); orr <= boost(sr, cfg[31:30]); end
assign pcm_l = ol;
assign pcm_r = orr;

// 48 kHz from 53.8112 MHz (27 x 285/143): add 286, wrap at 320625 (exact)
reg [18:0] aacc = 0;
always @(posedge clk_sys) begin
	pcm_ce <= 0;
	if (aacc >= 19'd320625 - 19'd286) begin aacc <= aacc + 19'd286 - 19'd320625; pcm_ce <= 1; end
	else aacc <= aacc + 19'd286;
end

sigma_delta dac_l (.clk(clk_sys), .din(pcm_l), .dout(audio_l));
sigma_delta dac_r (.clk(clk_sys), .din(pcm_r), .dout(audio_r));

endmodule
