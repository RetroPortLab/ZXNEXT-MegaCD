// NEXTMegaCD video: the Mega Drive picture to 1280x720p or 720x480p 60 Hz
// for HDMI and VGA, or 15 kHz RGB for SCART, with the OSD.  (SNESNext's
// video_snes.v with the Mega Drive's picture on its input.)
//
// A Mega Drive line is 3420 master clocks, in H32 (256 pixels of 10
// clocks) and H40 (320 of 8) alike.  The VDP gives a pixel on each ce_pix;
// the line's pixels go into a 4-line buffer, 12-bit colour (the VDP's 4
// bits a channel: 9-bit colour with shadow and highlight).
//
// 720p: clk_vid = 74.250 MHz, master clock x 1573/1140 (clocks_md.v), in
// CEA-861 720p's 750-line frame (0.35; 0.34 sent 786 lines of 1573 clocks,
// three to a console line, which a KOORUI monitor would not show): each
// console line is shown on 2.86 output lines (two or three), 1024 pixels
// wide (896 at 4:3) in the middle of 1280.  480p: 27.000 MHz (master clock x 143/285), so a console line is
// exactly two 858-clock lines; each is shown twice, 704 pixels wide.  H32
// and H40 fill the same width, as on a television.
//
// The output frame is re-aligned to the console's once a frame (a 262-line
// NTSC frame: 524 output lines at 480p; 313 PAL lines: 626; 720p: 750).
//
// GPL-3.0

module video_md
(
	// console side (clk_sys, the master clock)
	input         clk_sys,
	input   [3:0] r_in, g_in, b_in,
	input         ce_pix,
	input         hbl_in,       // horizontal blanking (1 = no picture)
	input         vbl_in,       // vertical blanking
	input         hs_in, vs_in, // the console's own syncs (active high), for 15 kHz RGB
	input         h40_in,       // 320 pixels a line (else 256)
	input         v30_in,       // 240 picture lines (else 224)
	input         rgb15k,
	input  [15:0] pcm_l,
	input  [15:0] pcm_r,
	input         pcm_ce,

	// options (any clock, quasi-static)
	input   [1:0] scanlines,    // 0 off, 1 25 %, 2 50 %, 3 75 %
	input         dvi_mode,
	input         aspect43,     // 720p: 896 pixels wide (4:3) instead of 1024
	input         mode720,      // HDMI as 1280x720p (clk_vid then 74.25 MHz) instead of 720x480p
	input         pal576,       // 0.34: PAL frames as 720x576p 50 Hz (not 720p, not 15 kHz)
	input         sharp,        // 720p: whole pixels (H40 4x, H32 5x, or 4x narrow)
	input         narrow,       // H32 at H40's pixel width (as a TV shows it), not stretched
	input         blend,        // each pixel mixed with the one before (composite-like)
	input         border,       // the VDP shows its border: frame the picture as a TV does

	// OSD (clk_sys port, from the control CPU)
	input         io_osd,
	input         io_strobe,
	input  [15:0] io_din,

	// clk_pix: 27.000 MHz, the 15 kHz RGB path; clk_vid: the output pixel
	// clock, clk_pix or 74.25 MHz (720p), clk_x5 five times it
	input         clk_pix,
	input         clk_vid,
	input         clk_x5,
	input         rst,

	output reg [7:0] vga_r, vga_g, vga_b,
	output reg    vga_hs, vga_vs,

	output  [3:0] tmds_p,
	output  [3:0] tmds_n,

	// measurements for the menu's info line (quasi-static)
	output reg [9:0]  dbg_md_lines = 0,     // console lines per frame
	output reg [20:0] dbg_frame_clks = 0,   // master clocks per frame
	output reg [9:0]  dbg_lock_v = 0,       // output line counter when the frame lock hits
	output reg [10:0] dbg_out_lines = 0     // output lines between two locks
);

function [7:0] x8(input [3:0] c); x8 = {c, c}; endfunction

// ------------------------------------------------------------------ input side (clk_sys)
// 4 lines x 512 pixels (320 used), 12-bit colour, one block RAM
reg  [11:0] lbuf [0:2047];
reg         hbl_d = 1, vbl_d = 1, hs_d = 0;
reg   [9:0] xin = 0;
reg   [1:0] lin = 0;
reg   [3:0] h40_l = 0;           // per buffer line: H40
reg         sync_t = 0;
reg  [20:0] fclk = 0;
reg   [9:0] flines = 0;
reg  [20:0] f_prev = 0;        // the frame that just ended: master clocks
reg   [9:0] n_prev = 0;        //                            lines
reg         fld_prev = 0, fld_cur = 0, v224_l = 0;
reg         first = 1;
reg  [11:0] pix_hold = 0;      // the colour shown now, for 15 kHz
// lines: the master clocks / 3420, rounded (x 1226 / 2^22)
wire [31:0] fl_n = ({11'd0, fclk} + 32'd1710) * 32'd1226;
// Lines start only where the horizontal blanking ends.  Without the border
// the VDP's VBL changes where its line counter steps, near the end of the
// picture (H40: after pixel 305), so the frame's VBL falls mid-line: 0.15
// and before started line 0 there, with 15 pixels of the line before, and
// showed it as a line of rubbish at the top.  Now the frame's first line is
// the first whole line after VBL falls, and a line runs to its HBL whatever
// VBL does (the last line's end).
reg         vseen = 1;         // VBL seen since the last frame start
reg         inl = 0;           // in a line's picture
wire        lstart  = ce_pix && !hbl_in && hbl_d && !vbl_in;
wire        vstart  = lstart && vseen;
wire  [1:0] lin_new = vstart ? 2'd0 : lin + 2'd1;
// (one write port, so the buffer is a block RAM: 0.7 wrote it from two
// places and Vivado made it of 1,000 LUTs)
wire        lb_we = lstart || (ce_pix && inl && !hbl_in && xin != 10'd512);
wire [10:0] lb_wa = lstart ? {lin_new, 9'd0} : {lin, xin[8:0]};
always @(posedge clk_sys) if (lb_we) lbuf[lb_wa] <= {r_in, g_in, b_in};
always @(posedge clk_sys) begin
	hs_d  <= hs_in;
	fclk  <= fclk + 1'd1;
	if (hs_in & ~hs_d) flines <= flines + 1'd1;
	if (ce_pix) begin
		hbl_d <= hbl_in;
		vbl_d <= vbl_in;
		pix_hold <= (hbl_in | vbl_in) ? 12'd0 : {r_in, g_in, b_in};
	end
	if (lstart) begin                          // a line's first pixel
		lin    <= lin_new;
		h40_l[lin_new] <= h40_in;
		xin    <= 10'd1;
		inl    <= 1;
	end
	else if (ce_pix && inl && !hbl_in && xin != 10'd512) xin <= xin + 1'd1;
	if (ce_pix && hbl_in) inl <= 0;
	if (ce_pix && vbl_in) vseen <= 1;
	if (vstart) begin                          // the frame's picture starts
		vseen <= 0;
		f_prev <= fclk; n_prev <= fl_n[31:22];
		fld_prev <= fld_cur; fld_cur <= ~fld_cur;
		v224_l <= ~v30_in;
		dbg_frame_clks <= fclk; dbg_md_lines <= flines;
		fclk <= 21'd1; flines <= 0;
		if (!first) sync_t <= ~sync_t;
		first <= 0;
	end
end

// ------------------------------------------------------------------ output timing (clk_vid)
// 480p (SNESNext 0.16's scheme): every line is 858 clocks (exactly half a
// console line: clocks_md.v) and a frame has 2 output lines per console line.
// The line count of the coming frame is the last one of the same field, so
// the frame lock normally finds the counters already right and moves
// nothing.  A frame that is not whole lines (an interlaced one: 262.5) has
// its difference (adj) in one line in the vertical blanking, ADJ_LINE.
//
// 720p (0.35): CEA-861 720p's own frame, for monitors that take nothing
// else (a KOORUI refused 0.34's 1573 x 786): 750 lines, the picture 720,
// vsync at 725-730, hsync 110 clocks after the picture (CEA's 720p60; 440
// for PAL frames, CEA's 720p50).  The frame stays locked to the console's,
// so a line is the console frame's length / 750: 1648.5 clocks for NTSC
// (60.05 Hz; CEA's 1650 at 60.00) and 1969.4 for PAL (50.27 Hz; CEA's 1980
// at 50.00).  The clocks are shared out evenly: each line is lq or lq + 1
// (line_q, line_r), no long or short line anywhere.  750 lines are not a
// whole multiple of the console's 262 / 313, so a console line is shown on
// 750/262 = 2.86 output lines (2.40 PAL): two or three, from a running sum
// (sq, sacc), with no frame buffer; the 4-line buffer stays 1 to 3 lines
// ahead of the output all frame.
reg        m720 = 0;
reg  [1:0] m720_s = 0;
wire [10:0] H_ACT = m720 ? 11'd1280 : 11'd720;
// NEXTMegaCD 0.34 (as NEXTNESLite 0.5): PAL frames (312 / 313 console
// lines, 624 / 626 output lines) can go out as 720x576p 50 Hz: 576 picture
// lines (288 console lines), 858-clock lines (CEA's 864, 0.7 % off: the
// console's line is two of them), syncs at CEA's places.
reg         m576 = 0;
reg         pal720 = 0;               // 720p of a PAL frame: 720p50's hsync place
wire [10:0] H_TOT = m720 ? 11'd1650 : 11'd858;   // (720p: until the first lock)
wire [9:0]  V_ACT = m720 ? 10'd720  : m576 ? 10'd576 : 10'd480;
wire [9:0]  V_SS  = m720 ? 10'd725  : m576 ? 10'd581 : 10'd489;
wire [9:0]  V_SE  = m720 ? 10'd730  : m576 ? 10'd586 : 10'd495;
wire [9:0]  ADJ_LINE = m720 ? 10'd722 : m576 ? 10'd578 : 10'd482;
localparam X0_480 = 11'd8;            // 480p: 704 pixels from x = 8

reg [10:0] h = 0;
reg  [9:0] v = 0;
reg [10:0] h_len = 11'd858;           // this line
// 720p: the hsync ends 220 clocks before the line does, whatever its length
// (CEA's back porch), so the picture starts the same time after every hsync.
// (0.35's first build had the hsync at a fixed 1390: a 1649-clock line then
// started a clock later after its hsync, and the KOORUI, which places the
// picture by the hsync, moved those lines a pixel right: a step down the
// picture's edge and in the menu's lines.)  The odd clock is in the front
// porch: 108 / 109 clocks (CEA 110), PAL 429 / 430 (CEA 440).
wire [10:0] H_SS  = m720 ? h_len - 11'd260 : m576 ? 11'd732 : 11'd736;
wire [10:0] H_SE  = m720 ? h_len - 11'd220 : m576 ? 11'd796 : 11'd798;
reg  [9:0] n_cur = 10'd262;           // console lines in the coming frame
// (v_tot follows the mode at once: with no game running there is no lock to
// set it, and a 480p count at 720p never reaches the picture's end or the
// vsync: 0.12's first build showed no picture in 720p before a game ran)
wire [9:0] v_tot = m720 ? 10'd750 : {n_cur[8:0], 1'b0};
reg  [2:0] sync_s = 0;
reg [10:0] m_out = 0;
reg signed [7:0] adj = 0;             // clocks added to the frame (see above)
// 720p: the lines after a lock are line_q clocks, the first line_r of them
// one more; j counts the lines since the lock (0: the one it fell in)
reg [10:0] line_q = 11'd1650;
reg  [9:0] line_r = 0;
reg  [9:0] jl = 10'd1023;
reg [10:0] len0 = 11'd1650;           // the length of line 0 (the lock's)
// 720p: the console line shown (sq, signed) and the running sum (sacc /
// 750 of a console line), set the line after each lock
reg  [9:0] sq = 10'h200;
reg  [9:0] sacc = 0;
reg        s_ok = 0, s_last = 0;
// second division: (frame - line 0) / 749 for line_q, line_r
reg  [4:0] d2_step = 0;
reg        d2_run = 0;
reg [20:0] d2_num = 0;
reg [10:0] d2_rem = 0;
reg [20:0] d2_q = 0;
wire [12:0] d2_try = {1'b0, d2_rem, d2_num[20]} - 13'd749;

// per field: the last frame's master clocks and lines
reg [20:0] tf [0:1];
reg  [9:0] tn [0:1];
reg  [1:0] tvalid = 0;
reg [20:0] f_in_s = 0;
reg  [9:0] n_in_s = 0;
reg        fp_s = 0, fc_s = 0, v224_s = 0, pal_s = 0, bd_s = 0;
initial begin tf[0] = 0; tf[1] = 0; tn[0] = 0; tn[1] = 0; end

// T = (F x NUM + carry) / DEN output clocks for the coming frame (restoring
// division, one bit per clock), then adj = T - v_tot x H_TOT.  NUM / DEN:
// 480p 143/285 (27 / 53.8112 MHz), 720p 1573/1140 (74.25 / 53.8112 MHz)
reg  [5:0] dv_step = 0;
reg  [1:0] dv_phase = 0;              // 0 idle, 1 dividing, 3 start
reg [32:0] dv_num = 0, dv_rem = 0;
reg [32:0] dv_q = 0;
reg [32:0] dv_den = 0;
reg [10:0] carry = 0;                 // remainder of the division, carried on
reg [20:0] t_nom = 0;                 // v_tot x H_TOT (quasi-static)
wire [10:0] NUM = m720 ? 11'd1573 : 11'd143;
wire [10:0] DEN = m720 ? 11'd1140 : 11'd285;
wire [33:0] dv_try = {dv_rem[31:0], dv_num[32]} - {1'b0, dv_den};

// output line 0 shows console picture line -top (top = 8 in 224-line mode,
// so it sits in the middle of 240); the lock is when the first picture line
// starts.  That line is complete one console line later; output line 0
// comes 2 output lines after that.  (v is set a clock after the lock,
// with the coming frame's line count and mode: v_tot changes from frame to
// frame in interlace.)
// With the border on, the picture's first line is the border's: top is then
// negative (lines skipped) to show the middle 240 of NTSC 243 / 259 and PAL
// 288 / 294 (V28 / V30).
// (576p: 288 console lines shown: V28 32 down, V30 24; with the border PAL
// V28's 288 all, V30's 294 less 3 at the top)
wire [9:0] top    = m576  ? (bd_s ? (v224_s ? 10'd0 : -10'd3) : (v224_s ? 10'd32 : 10'd24))
                  : !bd_s ? (v224_s ? 10'd8 : 10'd0)
                  : pal_s ? (v224_s ? -10'd24 : -10'd27)
                  :         (v224_s ? -10'd2  : -10'd10);
wire [9:0] k      = 10'd2;
// 720p: lines shown (picture or border), the middle on output line 360
function [9:0] v_lock720(input pal, input bd, input v224);
	case ({pal, bd, v224})
	3'b001: v_lock720 = 10'd35;    // NTSC 224: middle line 112
	3'b000: v_lock720 = 10'd12;    // NTSC 240: 120
	3'b011: v_lock720 = 10'd8;     // NTSC border 243: 121.5
	3'b010: v_lock720 = 10'd735;   // NTSC border 259: 129.5
	3'b101: v_lock720 = 10'd88;    // PAL 224: 112
	3'b100: v_lock720 = 10'd68;    // PAL 240: 120
	3'b111: v_lock720 = 10'd11;    // PAL border 288: 144
	default: v_lock720 = 10'd4;    // PAL border 294: 147
	endcase
endfunction
wire [9:0] p_all  = !bd_s ? (v224_s ? 10'd224 : 10'd240)
                  : pal_s ? (v224_s ? 10'd288 : 10'd294)
                  :         (v224_s ? 10'd243 : 10'd259);

always @(posedge clk_vid) begin
	m720_s   <= {m720_s[0], mode720};
	m720     <= m720_s[1];
	m576     <= !m720 && !rgb15k && pal576 && n_cur > 10'd280;
	sync_s   <= {sync_s[1:0], sync_t};
	t_nom    <= v_tot * H_TOT;

	// the division
	if (dv_phase == 2'd1) begin
		if (!dv_try[33]) begin dv_rem <= dv_try[32:0]; dv_q <= {dv_q[31:0], 1'b1}; end
		else begin dv_rem <= {dv_rem[31:0], dv_num[32]}; dv_q <= {dv_q[31:0], 1'b0}; end
		dv_num  <= {dv_num[31:0], 1'b0};
		dv_step <= dv_step + 1'd1;
		if (dv_step == 6'd32) begin : done
			reg [32:0] q;
			reg [21:0] d;
			q = dv_try[33] ? {dv_q[31:0], 1'b0} : {dv_q[31:0], 1'b1};
			carry <= dv_try[33] ? {dv_rem[9:0], dv_num[32]} : dv_try[10:0];
			d = q[21:0] - {1'b0, t_nom};
			// (a frame within 60 clocks of whole lines; else nothing, and
			// the lock puts it right)
			if (m720) begin
				// 720p: no adj; lines 1..749 share out the frame less line 0
				adj <= 0;
				if (q[32:21] == 0) begin d2_num <= q[20:0] - {10'd0, len0}; d2_rem <= 0; d2_q <= 0; d2_step <= 0; d2_run <= 1; end
				else carry <= 0;
			end
			else if (q[32:22] == 0 && ($signed(d) < 22'sd60) && ($signed(d) > -22'sd60)) adj <= d[7:0];
			else begin adj <= 0; carry <= 0; end
			dv_step  <= 0;
			dv_phase <= 0;
		end
	end

	// the second division (720p): 21 steps
	if (d2_run) begin
		if (!d2_try[12]) begin d2_rem <= d2_try[10:0]; d2_q <= {d2_q[19:0], 1'b1}; end
		else begin d2_rem <= {d2_rem[9:0], d2_num[20]}; d2_q <= {d2_q[19:0], 1'b0}; end
		d2_num  <= {d2_num[19:0], 1'b0};
		d2_step <= d2_step + 1'd1;
		if (d2_step == 5'd20) begin : d2_done
			reg [20:0] q2;
			reg [10:0] r2;
			q2 = d2_try[12] ? {d2_q[19:0], 1'b0} : {d2_q[19:0], 1'b1};
			r2 = d2_try[12] ? {d2_rem[9:0], d2_num[20]} : d2_try[10:0];
			// (a line of 1500 to 2100 clocks: 720p50 to 720p60 and a bit;
			// anything else is no console frame, and CEA's 1650 stays)
			if (q2 >= 21'd1500 && q2 <= 21'd2100) begin line_q <= q2[10:0]; line_r <= r2[9:0]; end
			else begin line_q <= 11'd1650; line_r <= 0; carry <= 0; end
			d2_run <= 0;
		end
	end

	if (h == h_len - 1'd1) begin : line_end
		reg [9:0] nl, jn;
		reg [10:0] sa, s0;
		nl = (v >= v_tot - 1'd1) ? 10'd0 : v + 1'd1;
		jn = (jl == 10'd1023) ? jl : jl + 1'd1;
		h <= 0;
		v <= nl;
		jl <= jn;
		if (m720) h_len <= (jn != 0 && jn <= line_r) ? line_q + 1'd1 : line_q;
		else h_len <= (nl == ADJ_LINE) ? H_TOT + {{3{adj[7]}}, adj} : H_TOT;
		// the console line on the next output line: 3 lines after the lock
		// it reaches the frame's line 0, n_cur / 750 a line
		sa = {1'b0, sacc} + {1'b0, n_cur};
		s0 = 11'd1500 - {1'b0, n_cur} - {n_cur, 1'b0};
		if (jn == 10'd1) begin sq <= -10'd2; sacc <= s0[9:0]; s_ok <= 1; end
		else if (sa >= 11'd750) begin sacc <= sa[9:0] - 10'd750; if (sq != 10'h1FF) sq <= sq + 1'd1; end
		else sacc <= sa[9:0];
	end
	else h <= h + 1'd1;
	if (h == h_len - 1'd1) m_out <= m_out + 1'd1;

	if (sync_s[2] ^ sync_s[1]) begin
		// (the input side's frame values are stable until its next frame)
		f_in_s <= f_prev; n_in_s <= n_prev;
		fp_s <= fld_prev; fc_s <= fld_cur; v224_s <= v224_l;
		pal_s <= n_prev > 10'd290; bd_s <= border;
		tf[fld_prev] <= f_prev; tn[fld_prev] <= n_prev;
		tvalid[fld_prev] <= 1'b1;
		dbg_lock_v <= v; dbg_out_lines <= m_out; m_out <= 0;
		jl <= 0; len0 <= h_len;
		// normally v and h are already right here; only a change of frame
		// length (or the start) moves them (v: the next clock)
		if (h > 11'd7 || h < 11'd1) h <= 11'd4;
		dv_phase <= 2'd3;                  // start the sum next clock
	end
	else if (dv_phase == 2'd3) begin
		// the coming frame is of field fc_s: its last length, else the one
		// just measured
		begin : start
			reg [20:0] f;
			reg [9:0]  n, vt;
			reg [10:0] lr;
			f = tvalid[fc_s] ? tf[fc_s] : f_in_s;
			n = tvalid[fc_s] ? tn[fc_s] : n_in_s;
			if (!(n > 10'd250 && n < 10'd330)) n = 10'd262;   // no sensible frame (or interlace's 525 as one)
			vt = m720 ? n + {n[8:0], 1'b0} : {n[8:0], 1'b0};
			n_cur <= n;
			pal720 <= n > 10'd290;
			lr = {1'b0, vt} - {1'b0, k} + {top, 1'b0} - 11'd2;
			// 720p: the line the lock falls in puts the middle of the
			// picture on line 360 (the console line it shows comes 4 + c x
			// 750/n lines after the lock, c the middle one; table: 356 less
			// that, mod 750)
			if (m720) v <= v_lock720(n > 10'd290, bd_s, v224_s);
			else v <= (lr >= {1'b0, vt}) ? lr[9:0] - vt : lr[9:0];
			dv_num  <= {12'd0, f} * NUM + carry;
			dv_den  <= {22'd0, DEN};
			dv_rem  <= 0; dv_q <= 0; dv_step <= 0;
		end
		dv_phase <= 2'd1;
	end
end

// the source line: 720p v/3, 480p v/2, minus top
reg  [9:0] vq = 0;
reg  [1:0] vr = 0;
reg  [9:0] v_prev = 0;
reg        v_ok = 0;
always @(posedge clk_vid) begin
	v_prev <= v;
	if (v != v_prev) begin
		if (v == 10'd0) begin vq <= 0; vr <= 0; v_ok <= 1; end
		else if (v == v_prev + 1'd1) begin
			if (vr == k[1:0] - 1'd1) begin vr <= 0; vq <= vq + 1'd1; end else vr <= vr + 1'd1;
		end
		else v_ok <= 0;                   // the frame lock jumped: blank until line 0
	end
end
wire [10:0] src_s = m720 ? {sq[9], sq} : {1'b0, vq} - {top[9], top};   // signed: < 0 above the picture
wire        src_in = m720 ? (!sq[9] && sq < p_all)
                   : !src_s[10] && (bd_s ? vq < (m576 ? 10'd288 : 10'd240) : src_s[9:0] < (v224_s ? 10'd224 : 10'd240));
wire  [1:0] src_line = src_s[1:0];

// the pixel: a step of NX/DENX source pixels per output pixel from x = X0,
// SKIP source pixels in (a picture wider than the screen is cropped evenly).
// H40 (320) and H32 (256) fill the same width: 480p 704 wide (5/11, 4/11),
// 720p 1024 (5/16, 4/16), 720p 4:3 896 (5/14, 4/14); narrow H32 keeps H40's
// pixel (5/..); sharp 720p is whole pixels (1/4, H32 1/5).  The border adds
// 27 pixels (H40 347, H32 283).  (The table: /tmp/tab.py in the notes.)
reg         a43 = 0, h40_o = 0, shp = 0, nar = 0, bdo = 0;
always @(posedge clk_vid) begin a43 <= aspect43; h40_o <= h40_l[src_line]; shp <= sharp; nar <= narrow; bdo <= bd_s; end
reg   [4:0] t_nx, t_den, t_skip;
reg  [10:0] t_x0, t_xw;
always @* begin
	case ({shp, a43, m720, bdo, h40_o, nar})
	6'd0: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd1: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd78; t_xw = 11'd564; t_skip = 5'd0; end
	6'd2: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd3: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd4: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd5: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd48; t_xw = 11'd623; t_skip = 5'd0; end
	6'd6: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd7: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd8: begin t_nx = 5'd4; t_den = 5'd16; t_x0 = 11'd128; t_xw = 11'd1024; t_skip = 5'd0; end
	6'd9: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd230; t_xw = 11'd820; t_skip = 5'd0; end
	6'd10: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd128; t_xw = 11'd1024; t_skip = 5'd0; end
	6'd11: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd128; t_xw = 11'd1024; t_skip = 5'd0; end
	6'd12: begin t_nx = 5'd4; t_den = 5'd16; t_x0 = 11'd74; t_xw = 11'd1132; t_skip = 5'd0; end
	6'd13: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd187; t_xw = 11'd906; t_skip = 5'd0; end
	6'd14: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd84; t_xw = 11'd1111; t_skip = 5'd0; end
	6'd15: begin t_nx = 5'd5; t_den = 5'd16; t_x0 = 11'd84; t_xw = 11'd1111; t_skip = 5'd0; end
	6'd16: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd17: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd78; t_xw = 11'd564; t_skip = 5'd0; end
	6'd18: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd19: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd20: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd21: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd48; t_xw = 11'd623; t_skip = 5'd0; end
	6'd22: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd23: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd24: begin t_nx = 5'd4; t_den = 5'd14; t_x0 = 11'd192; t_xw = 11'd896; t_skip = 5'd0; end
	6'd25: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd281; t_xw = 11'd717; t_skip = 5'd0; end
	6'd26: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd192; t_xw = 11'd896; t_skip = 5'd0; end
	6'd27: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd192; t_xw = 11'd896; t_skip = 5'd0; end
	6'd28: begin t_nx = 5'd4; t_den = 5'd14; t_x0 = 11'd144; t_xw = 11'd991; t_skip = 5'd0; end
	6'd29: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd243; t_xw = 11'd793; t_skip = 5'd0; end
	6'd30: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd154; t_xw = 11'd972; t_skip = 5'd0; end
	6'd31: begin t_nx = 5'd5; t_den = 5'd14; t_x0 = 11'd154; t_xw = 11'd972; t_skip = 5'd0; end
	6'd32: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd33: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd78; t_xw = 11'd564; t_skip = 5'd0; end
	6'd34: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd35: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd36: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd37: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd48; t_xw = 11'd623; t_skip = 5'd0; end
	6'd38: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd39: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd40: begin t_nx = 5'd1; t_den = 5'd5; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd41: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd128; t_xw = 11'd1024; t_skip = 5'd0; end
	6'd42: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd43: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd44: begin t_nx = 5'd1; t_den = 5'd5; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	6'd45: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd74; t_xw = 11'd1132; t_skip = 5'd0; end
	6'd46: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	6'd47: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	6'd48: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd49: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd78; t_xw = 11'd564; t_skip = 5'd0; end
	6'd50: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd51: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	6'd52: begin t_nx = 5'd4; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd53: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd48; t_xw = 11'd623; t_skip = 5'd0; end
	6'd54: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd55: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd0; t_xw = 11'd720; t_skip = 5'd10; end
	6'd56: begin t_nx = 5'd1; t_den = 5'd5; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd57: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd128; t_xw = 11'd1024; t_skip = 5'd0; end
	6'd58: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd59: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd0; end
	6'd60: begin t_nx = 5'd1; t_den = 5'd5; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	6'd61: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd74; t_xw = 11'd1132; t_skip = 5'd0; end
	6'd62: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	6'd63: begin t_nx = 5'd1; t_den = 5'd4; t_x0 = 11'd0; t_xw = 11'd1280; t_skip = 5'd13; end
	default: begin t_nx = 5'd5; t_den = 5'd11; t_x0 = 11'd8; t_xw = 11'd704; t_skip = 5'd0; end
	endcase
end
reg   [4:0] NX = 5'd5, DENX = 5'd11, SKIP = 0;
reg  [10:0] X0 = 11'd8, XW = 11'd704, X0S = 11'd7;
always @(posedge clk_vid) begin
	NX <= t_nx; DENX <= t_den; X0 <= t_x0; XW <= t_xw; SKIP <= t_skip;
	X0S <= (t_x0 == 11'd0) ? h_len - 1'd1 : t_x0 - 1'd1;
end
reg   [4:0] hx = 0;
reg   [8:0] sx = 0;
always @(posedge clk_vid) begin
	if (h == X0S) begin hx <= 0; sx <= {4'd0, SKIP}; end
	else if (hx + NX >= DENX) begin hx <= hx + NX - DENX; sx <= sx + 1'd1; end
	else hx <= hx + NX;
end
wire        in_x   = (h >= X0) && (h < X0 + XW);
wire  [8:0] sample = sx;

reg  [11:0] pix12, pprev = 0;
reg   [8:0] smp_d = 0;
reg         de0 = 0, hs0 = 0, vs0 = 0, odd0 = 0, pic0 = 0;
// 720p scanlines (0.35): a console line is 2.86 output lines, so the dark
// line can't fall on whole lines evenly (3, 3, 3, 3, 3, 3, 2 looked uneven).
// The dark band is one output line high at the end of each console line,
// placed exactly, and each output line is dimmed by how much of it the band
// covers, in quarters (sc_w 0..4): the same darkness per console line, evenly
// spaced, the edge shared between two lines.
// The band is [750k - n, 750k) in 1/750ths of a console line; this output
// line is [sacc, sacc + n): covered sacc + 2n - 750 before the boundary's
// line, 750 - sacc in it.
reg   [9:0] n8_1 = 33, n8_3 = 98, n8_5 = 164, n8_7 = 229;   // n x 1/8, 3/8, 5/8, 7/8
reg   [2:0] sc_w = 0;
always @(posedge clk_vid) begin : scw
	reg [11:0] a1, a2;
	reg [10:0] sc_ov;
	n8_1 <= {3'd0, n_cur[9:3]};
	n8_3 <= {3'd0, n_cur[9:3]} + {2'd0, n_cur[9:2]};
	n8_5 <= {1'd0, n_cur[9:1]} + {3'd0, n_cur[9:3]};
	n8_7 <= n_cur - {3'd0, n_cur[9:3]};
	a1 = {2'd0, sacc} + {2'd0, n_cur};
	a2 = a1 + {2'd0, n_cur};
	sc_ov  = (a1 >= 12'd750) ? 11'd750 - {1'b0, sacc} : (a2 > 12'd750) ? a2[10:0] - 11'd750 : 11'd0;
	sc_w  <= (sc_ov >= {1'b0, n8_7}) ? 3'd4 : (sc_ov >= {1'b0, n8_5}) ? 3'd3 :
	         (sc_ov >= {1'b0, n8_3}) ? 3'd2 : (sc_ov >= {1'b0, n8_1}) ? 3'd1 : 3'd0;
end
always @(posedge clk_vid) begin
	pix12 <= lbuf[{src_line, sample}];
	smp_d <= sample;
	if (sample != smp_d) pprev <= pix12;   // the source pixel before this one
	de0  <= (h < H_ACT) && (v < V_ACT);
	pic0 <= in_x && src_in && (m720 ? s_ok : v_ok);
	hs0  <= (h >= H_SS) && (h < H_SE);
	// (CEA-861: the vsync edges coincide with an hsync's leading edge)
	if (h == H_SS) vs0 <= (v >= V_SS) && (v < V_SE);
	odd0 <= m720 ? ({1'b0, sacc} + {1'b0, n_cur} >= 11'd750) : vr[0];   // the console line's last
end

// 4 bits to 8, then scanlines on the last line of each group
reg  [1:0] sl_p = 0;
always @(posedge clk_vid) sl_p <= scanlines;
function [7:0] dim(input [7:0] c, input [1:0] s);
	case (s)
		2'd1: dim = c - {2'b00, c[7:2]};
		2'd2: dim = {1'b0, c[7:1]};
		2'd3: dim = {2'b00, c[7:2]};
		default: dim = c;
	endcase
endfunction

reg  [23:0] rgb1;
// c dimmed towards d by w quarters
function [7:0] part(input [7:0] c, input [7:0] d, input [2:0] w);
	reg [7:0] e;
	begin
		e = c - d;
		case (w)
			3'd0: part = c;
			3'd1: part = c - {2'b00, e[7:2]};
			3'd2: part = c - {1'b0, e[7:1]};
			3'd3: part = c - {1'b0, e[7:1]} - {2'b00, e[7:2]};
			default: part = d;
		endcase
	end
endfunction
reg         bl_s = 0;
always @(posedge clk_vid) bl_s <= blend;
// composite blend: the mean of the pixel and the one before, 8 bits
function [7:0] mix(input [3:0] a, input [3:0] b);
	reg [4:0] t;
	begin t = a + b; mix = {t, 3'b000} + {4'd0, t[4:1]}; end
endfunction
wire  [7:0] c_r = bl_s ? mix(pix12[11:8], pprev[11:8]) : x8(pix12[11:8]);
wire  [7:0] c_g = bl_s ? mix(pix12[7:4],  pprev[7:4])  : x8(pix12[7:4]);
wire  [7:0] c_b = bl_s ? mix(pix12[3:0],  pprev[3:0])  : x8(pix12[3:0]);
reg         de1 = 0, hs1 = 0, vs1 = 0;
always @(posedge clk_vid) begin
	rgb1 <= !(de0 && pic0) ? 24'd0
	      : m720 ? {part(c_r, dim(c_r, sl_p), sc_w), part(c_g, dim(c_g, sl_p), sc_w), part(c_b, dim(c_b, sl_p), sc_w)}
	      : odd0 ? {dim(c_r, sl_p), dim(c_g, sl_p), dim(c_b, sl_p)} : {c_r, c_g, c_b};
	de1 <= de0; hs1 <= hs0; vs1 <= vs0;
end

// ------------------------------------------------------------------ 15 kHz RGB
// The console's own picture, sampled in clk_pix.  In RGB mode the menu goes
// on this signal instead (HDMI keeps the 480p picture without it).
reg  [11:0] p15_s = 0;
reg  [2:0] c15_s = 0;          // {blank, hs, vs}
reg  [23:0] rgb15 = 0;
reg         de15 = 0, hs15 = 0, vs15 = 0, sel15 = 0, hs_q15 = 0;
reg  [12:0] idle15 = 13'h1FFF;
reg  [10:0] h15 = 0;
reg   [8:0] v15 = 0;
always @(posedge clk_pix) begin
	sel15 <= rgb15k;
	p15_s <= pix_hold;
	c15_s <= {hbl_in | vbl_in, hs_in, vs_in};
	// black outside the picture: a TV takes its black level from the back
	// porch, so colour there darkens everything
	// no console picture (not running yet): a 15 kHz frame of our own, so
	// the menu is still there
	hs_q15 <= c15_s[1];
	if (c15_s[1] & ~hs_q15) idle15 <= 0;
	else if (idle15 != 13'h1FFF) idle15 <= idle15 + 1'd1;
	if (h15 == 11'd1715) begin h15 <= 0; v15 <= (v15 == 9'd261) ? 9'd0 : v15 + 1'd1; end
	else h15 <= h15 + 1'd1;
	if (idle15 == 13'h1FFF) begin
		rgb15 <= 24'd0;
		de15  <= (h15 >= 11'd330) && (h15 < 11'd1690) && (v15 >= 9'd20) && (v15 < 9'd260);
		hs15  <= h15 < 11'd127;
		vs15  <= v15 < 9'd3;
	end
	else begin
		rgb15 <= c15_s[2] ? 24'd0 : {x8(p15_s[11:8]), x8(p15_s[7:4]), x8(p15_s[3:0])};
		de15  <= ~c15_s[2];
		hs15  <= c15_s[1];
		vs15  <= c15_s[0];
	end
end

// the menu's input: the HDMI/VGA picture, or the 15 kHz one in RGB mode
reg  [23:0] rgb_o = 0;
reg         de_o = 0, hs_o = 0, vs_o = 0;
always @(posedge clk_vid) begin
	rgb_o <= sel15 ? rgb15 : rgb1;
	de_o  <= sel15 ? de15  : de1;
	hs_o  <= sel15 ? hs15  : hs1;
	vs_o  <= sel15 ? vs15  : vs1;
end

// ------------------------------------------------------------------ OSD
wire [23:0] rgb2;
wire        de2, hs2, vs2;
osd osd
(
	.clk_sys   (clk_sys),
	.io_osd    (io_osd),
	.io_strobe (io_strobe),
	.io_din    (io_din),
	.clk_video (clk_vid),
	.din       (rgb_o),
	.de_in     (de_o),
	.vs_in     (vs_o),
	.hs_in     (hs_o),
	.dout      (rgb2),
	.de_out    (de2),
	.vs_out    (vs2),
	.hs_out    (hs2),
	.osd_status()
);

// VGA: the same 480p signal, syncs negative; or 15 kHz RGB with composite
// sync on the hsync pin (vsync pin high), as the Next does in RGB mode.  In
// 720p mode the VGA connector is off (the Next's VGA DAC path is made for
// clocks around 27 MHz); its pins are clocked by the 480p clock.
always @(posedge clk_vid) begin
	{vga_r, vga_g, vga_b} <= (de2 && !m720) ? rgb2 : 24'd0;
	vga_hs <= m720 ? 1'b1 : sel15 ? ~(hs2 ^ vs2) : ~hs2;
	vga_vs <= m720 ? 1'b1 : sel15 ? 1'b1 : ~vs2;
end

// ------------------------------------------------------------------ audio into clk_vid
reg        smp_t = 0;
reg [31:0] smp;
always @(posedge clk_sys) if (pcm_ce) begin smp <= {pcm_l, pcm_r}; smp_t <= ~smp_t; end

reg  [2:0] smp_s = 0;
reg [31:0] smp_pix;
always @(posedge clk_vid) begin
	smp_s <= {smp_s[1:0], smp_t};
	if (smp_s[2] ^ smp_s[1]) smp_pix <= smp;
end

// 48 kHz from 27.000 MHz: add 16, wrap at 9000; from 74.250 MHz (720p):
// wrap at 24750 (both exactly 48000 Hz)
reg [14:0] acc = 0;
reg        audio_ce = 0;
wire [14:0] acc_wrap = m720 ? 15'd24750 : 15'd9000;
always @(posedge clk_vid) begin
	audio_ce <= 0;
	if (acc >= acc_wrap - 15'd16) begin acc <= acc + 15'd16 - acc_wrap; audio_ce <= 1; end
	else acc <= acc + 15'd16;
end

// ------------------------------------------------------------------ TMDS
reg [3:0] rst_pix = 4'hF;
reg       m720_q = 0;
always @(posedge clk_vid or posedge rst)
	if (rst) begin rst_pix <= 4'hF; m720_q <= 0; end
	else begin
		m720_q <= m720;
		// a change of mode resets the transmitter and the serialisers too
		rst_pix <= (m720_q != m720) ? 4'hF : {rst_pix[2:0], 1'b0};
	end

// HDMI: the 480p picture with the menu; in 15 kHz RGB mode the menu is on the
// RGB picture, so HDMI keeps the 480p picture without it
reg [23:0] h_rgb = 0;
reg        h_de = 0, h_hs = 0, h_vs = 0;
always @(posedge clk_vid) begin
	h_rgb <= sel15 ? (de1 ? rgb1 : 24'd0) : (de2 ? rgb2 : 24'd0);
	h_de  <= sel15 ? de1 : de2;
	// (wire level: 480p syncs negative, 720p positive)
	h_hs  <= sel15 ? ~hs1 : m720 ? hs2 : ~hs2;
	h_vs  <= sel15 ? ~vs1 : m720 ? vs2 : ~vs2;
end

wire [9:0] tmds0, tmds1, tmds2;
// (VIDEO_RATE sizes the audio clock counter: the faster of the two)
hdmi_tx #(.VIDEO_RATE(74.25E6), .VIDEO_RATE_HZ(74250000), .AUDIO_RATE(48000), .VIC(2)) tx
(
	.clk     (clk_vid),
	.vic     (m720 ? (pal720 ? 7'd19 : 7'd4) : m576 ? 7'd17 : 7'd2),
	.reset   (rst_pix[3]),
	.rgb_in  (h_rgb),
	.de_in   (h_de),
	.hs_in   (h_hs),
	.vs_in   (h_vs),
	.audio_ce(audio_ce),
	.audio_l (smp_pix[31:16]),
	.audio_r (smp_pix[15:0]),
	.dvi_mode(dvi_mode),
	.tmds0   (tmds0),
	.tmds1   (tmds1),
	.tmds2   (tmds2)
);

// serialiser (SNESNext 0.14, as PCENext 0.9): the Next core's own scheme,
// as AmigaNext and hdmi_out_xilinx_a7.vhd in the Next core: the 5x clock
// shifts two bits a clock into ODDRs.  (0.12 and 0.13 used OSERDESE2 10:1 at
// 720p's 371.25 MHz and a KOORUI monitor showed no signal; PCENext 0.9, with
// the same clocks and 720p timing on this scheme, works on it.)  clk_x5 and
// clk_vid come from the same PLL, in phase, so the words cross as related
// clocks.
//
// 0.29, two changes for a KOORUI monitor that stays black when 720p is chosen
// in the menu after 480p (720p from power-on works, and so does the bench):
//
// - a change between 480p and 720p takes the signal away for 2.3 s (all four
//   pairs held still, the clock too).  The pixel clock otherwise goes from
//   one rate to the other without a gap, and a monitor that has settled on
//   480p may never look at the new mode.  (0.27 tried 0.4 s, which that
//   monitor rode through.)
//
// - the word is taken into the shift register at a fixed place, three of
//   the fast clocks after the pixel clock's edge.  It used to be wherever
//   the count of five happened to stand after the two clock switches had
//   changed over, which could be on the pixel clock's edge itself: allowed
//   by the timing report, but with nothing to spare at 371 MHz.  ph_t turns
//   over with every pixel; the fast clock sees it change one clock after the
//   pixel clock's edge and sets the count from that.
reg  [1:0] mq_s = 0;
reg        mq_q = 0, mute = 0;
reg [26:0] mute_c = 0;
always @(posedge clk_sys) begin
	mq_s <= {mq_s[0], mode720};
	mq_q <= mq_s[1];
	if (mq_q != mq_s[1]) begin mute <= 1; mute_c <= 0; end
	else if (mute) begin mute_c <= mute_c + 1'd1; if (mute_c == 27'd100000000) mute <= 0; end   // 2.3 s at 42.9 MHz
end
reg ph_t = 0;
always @(posedge clk_vid) ph_t <= ~ph_t;
`ifndef SIM
(* ASYNC_REG = "TRUE" *) reg [1:0] mute_x = 0;
always @(posedge clk_x5) mute_x <= {mute_x[0], mute};
reg       ph_a = 0, ph_b = 0;
reg [2:0] mod5 = 0;
reg [9:0] sh_r = 0, sh_g = 0, sh_b = 0, sh_c = 0;
always @(posedge clk_x5) begin
	ph_a <= ph_t;
	ph_b <= ph_a;
	if (mod5[2]) begin
		mod5 <= 0;
		sh_r <= mute_x[1] ? 10'd0 : tmds2;
		sh_g <= mute_x[1] ? 10'd0 : tmds1;
		sh_b <= mute_x[1] ? 10'd0 : tmds0;
		sh_c <= mute_x[1] ? 10'd0 : 10'b0000011111;
	end
	else begin
		mod5 <= mod5 + 1'd1;
		sh_r <= {2'b00, sh_r[9:2]};
		sh_g <= {2'b00, sh_g[9:2]};
		sh_b <= {2'b00, sh_b[9:2]};
		sh_c <= {2'b00, sh_c[9:2]};
	end
	if (ph_a != ph_b) mod5 <= 3'd4;      // two clocks after the pixel clock's edge: the word is taken on the next
end

wire [1:0] bits [0:3];
assign bits[0] = sh_b[1:0];
assign bits[1] = sh_g[1:0];
assign bits[2] = sh_r[1:0];
assign bits[3] = sh_c[1:0];

genvar i;
generate for (i = 0; i < 4; i = i + 1) begin : ser
	wire q;
	ODDR #(.DDR_CLK_EDGE("SAME_EDGE"), .INIT(1'b0), .SRTYPE("ASYNC")) oddr
		(.Q(q), .C(clk_x5), .CE(1'b1), .D1(bits[i][0]), .D2(bits[i][1]), .R(1'b0), .S(1'b0));
	OBUFDS #(.IOSTANDARD("TMDS_33")) obuf (.I(q), .O(tmds_p[i]), .OB(tmds_n[i]));
end endgenerate
`else
assign tmds_p = 4'd0;
assign tmds_n = 4'hF;
`endif

endmodule
