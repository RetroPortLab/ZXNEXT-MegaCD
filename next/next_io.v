// AmigaNext small I/O blocks for the Spectrum Next board.
//
// GPL-3.0

// First-order sigma-delta DAC for the Next's analogue audio outputs.
module sigma_delta
(
	input         clk,
	input  [15:0] din,      // signed
	output reg    dout
);
reg [16:0] acc = 0;
always @(posedge clk) begin
	acc  <= {1'b0, acc[15:0]} + {1'b0, ~din[15], din[14:0]};
	dout <= acc[16];
end
endmodule


// Linear interpolation between the samples of a stereo stream (0.26).  The
// console's sound arrives at 32 kHz and an MSU-1 track at 44.1 kHz; HDMI
// takes a sample at 48 kHz and the jack's modulator one every clock.  Until
// 0.25 both were given the last sample that had arrived, so HDMI repeated
// one sample in three of the console's (or dropped into the middle of a
// step) and the jack put out stair-steps.  Here the output moves in a
// straight line from each sample to the next, one sample behind the stream.
// STEP is 2^20 / the stream's period in clocks.
module audio_interp #(parameter STEP = 782)
(
	input                    clk,
	input                    stb,        // a new sample is on din
	input      signed [15:0] din_l,
	input      signed [15:0] din_r,
	output reg signed [15:0] out_l = 0,
	output reg signed [15:0] out_r = 0
);
reg signed [15:0] c_l = 0, c_r = 0;      // the newest sample
reg signed [15:0] p_l = 0, p_r = 0;      // the one before: where the line starts
reg signed [16:0] d_l = 0, d_r = 0;      // newest - the one before
reg        [20:0] ph = 21'h100000;       // how far along the line; [20] = at its end
wire       [8:0]  fr = ph[20] ? 9'd256 : {1'b0, ph[19:12]};
reg signed [15:0] q_l = 0, q_r = 0;
reg signed [26:0] m_l = 0, m_r = 0;
wire signed [18:0] s_l = q_l + m_l[26:8];
wire signed [18:0] s_r = q_r + m_r[26:8];
always @(posedge clk) begin
	if (stb) begin
		p_l <= c_l; c_l <= din_l; d_l <= din_l - c_l;
		p_r <= c_r; c_r <= din_r; d_r <= din_r - c_r;
		ph  <= 0;
	end
	else if (!ph[20]) ph <= ph + STEP[20:0];
	// (the start of the line is delayed with the product, so the two always
	// belong to the same pair of samples)
	q_l <= p_l; m_l <= d_l * $signed({1'b0, fr});
	q_r <= p_r; m_r <= d_r * $signed({1'b0, fr});
	out_l <= s_l[15:0];
	out_r <= s_r[15:0];
end
endmodule


// Next joystick ports.  Both 9-pin ports share one set of input pins; the
// FPGA selects the port with joysel.  Pins are active low (Atari wiring):
// 1 up, 2 down, 3 left, 4 right, 6 fire 1, 9 fire 2.
// Output format matches Minimig's _joy inputs once inverted:
// joy = {fire2, fire1, up, down, left, right}, active high.
module next_joystick #(
	parameter SLOT = 56749,          // 2 ms in clk cycles, minus 1 (28.375 MHz)
	parameter STEP = 339,            // 12 us, minus 1
	parameter MID  = 300             // sample point within a step
)(
	input            clk,
	input            p1, p2, p3, p4, p6, p9,
	input            md_en,          // Mega Drive pad scan (CD32 mode): pin 7 is driven as select
	output reg       sel = 0,
	output reg       p7 = 1,
	output reg [5:0] joy_l = 0,      // {fire2, fire1, up, down, left, right}
	output reg [5:0] joy_r = 0,
	output reg [5:0] ext_l = 0,      // Mega Drive extras {mode, start, A, X, Y, Z}
	output reg [5:0] ext_r = 0
);
// Atari/2-button sticks: the two ports are multiplexed by sel, sampled half
// way through each 32-clock select period.
//
// Mega Drive pads: each port gets a 2 ms slot.  Pin 7 is toggled 8 times
// (12 us steps) at the start of the slot: high = directions, B, C; low = A,
// Start (left/right read low on a pad); the 4th high of a 6-button pad gives
// Z Y X Mode on the direction lines.  The rest of the slot keeps pin 7 high
// so the pad's step counter resets (it needs 1.5 ms).
reg  [4:0] cnt = 0;
reg [16:0] t = 0;                    // slot time, 0..SLOT (2 ms)
reg  [9:0] sub = 0;                  // 0..STEP within a 12 us step
reg  [3:0] step = 0;                 // 0..7 toggling, 8 = idle until the slot ends
reg  [5:0] cur;
reg  [5:0] ext;
reg        six;
wire       mid  = (sub == MID);
always @(posedge clk) begin
	if (!md_en) begin
		p7  <= 1;
		t   <= 0; sub <= 0; step <= 0;
		cnt <= cnt + 5'd1;
		if (cnt == 5'd15) begin
			if (sel) joy_r <= ~{p9, p6, p1, p2, p3, p4};
			else     joy_l <= ~{p9, p6, p1, p2, p3, p4};
		end
		if (cnt == 5'd31) sel <= ~sel;
	end
	else begin
		t   <= (t == SLOT) ? 17'd0 : t + 17'd1;
		sub <= (sub == STEP || t == SLOT) ? 10'd0 : sub + 10'd1;
		if (t == SLOT) step <= 0;
		else if (sub == STEP && step != 4'd8) step <= step + 4'd1;
		if (t == SLOT) begin
			sel <= ~sel;
			if (sel) begin joy_r <= cur; ext_r <= ext; end
			else     begin joy_l <= cur; ext_l <= ext; end
		end
		p7 <= (step < 4'd8) ? ~step[0] : 1'b1;
		if (mid) case (step)
			4'd0: begin cur <= ~{p9, p6, p1, p2, p3, p4}; ext <= 0; six <= 0; end
			4'd1: if (!p3 && !p4) begin                 // a Mega Drive pad: A and Start
			          ext[3] <= ~p6;                      // A
			          ext[4] <= ~p9;                      // Start
			      end
			4'd5: six <= !p1 && !p2 && !p3 && !p4;
			4'd6: if (six) begin
			          ext[0] <= ~p1;                      // Z
			          ext[1] <= ~p2;                      // Y
			          ext[2] <= ~p3;                      // X
			          ext[5] <= ~p4;                      // Mode (Select on the SNES)
			      end
			default: ;
		endcase
	end
end
endmodule


// Next membrane keyboard scanner.  8 rows driven low one at a time,
// 7 columns read back (active low).  The 5 standard Spectrum columns plus
// the 2 extra Next columns for the extended keys.  Result is a 56-bit
// matrix, 1 = pressed, bit (row*7 + col).
module next_keyb
(
	input             clk,         // clk_sys
	output reg  [7:0] row_n = 8'hFE,
	input       [6:0] col_n,
	output reg [55:0] matrix = 0
);
reg [13:0] div = 0;          // ~0.58 ms per row
reg  [2:0] row = 0;
reg [55:0] work = 0;
always @(posedge clk) begin
	div <= div + 14'd1;
	if (&div) begin
		work[row*7 +: 7] <= ~col_n;
		if (row == 3'd7) matrix <= {~col_n, work[48:0]};
		row   <= row + 3'd1;
		row_n <= ~(8'd1 << (row + 3'd1));
	end
end
endmodule


// PS/2 receiver: delivers raw scan code bytes.
module ps2_rx
(
	input            clk,
	input            ps2_clk,
	input            ps2_dat,
	output reg [7:0] data = 0,
	output reg       strobe = 0
);
reg [2:0] cs = 3'b111;
reg [1:0] ds = 2'b11;
reg [10:0] sr = 0;
reg [3:0] n = 0;
reg [15:0] timeout = 0;
always @(posedge clk) begin
	cs <= {cs[1:0], ps2_clk};
	ds <= {ds[0], ps2_dat};
	strobe <= 0;
	if (cs[2:1] == 2'b10) begin           // falling edge of ps2 clock
		timeout <= 0;
		sr <= {ds[1], sr[10:1]};
		if (n == 4'd10) begin
			// 11th bit: start = sr[1], data = sr[9:2], parity = sr[10], stop = this bit
			n      <= 0;
			data   <= sr[9:2];
			strobe <= ~sr[1] & ds[1] & (^{sr[10], sr[9:2]});   // odd parity
		end
		else n <= n + 4'd1;
	end
	else if (~&timeout) timeout <= timeout + 16'd1;
	else n <= 0;                            // resync after ~2 ms idle
end
endmodule
