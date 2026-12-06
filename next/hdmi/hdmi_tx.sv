// AmigaNext HDMI transmitter with audio.
//
// Based on hdl-util/hdmi's hdmi.sv (MIT, Sameer Puri) but driven by the
// core's own video timing (DE/HS/VS from the line doubler + OSD) instead of
// a fixed CEA mode.  Line length, active width/height and frame height are
// learned from the incoming signal, then video guard bands, data island
// preambles/guards and packets (audio samples, audio clock regeneration,
// AVI / audio / SPD infoframes) are placed in the horizontal blanking
// exactly as hdl-util does.  Output is three 10-bit TMDS words per pixel.
//
// MIT (this file) / see LICENSE-MIT

module hdmi_tx
#(
	parameter real VIDEO_RATE = 28.375E6,
	parameter int  VIDEO_RATE_HZ = 28375000,
	parameter int  AUDIO_RATE = 48000,
	parameter int  VIC = 0              // CEA-861 video code (0 = none)
)
(
	input  logic        clk,          // pixel clock
	input  logic        reset,
	input  logic [6:0]  vic,          // PCENext: CEA-861 video code at run time (480p/720p)
	input  logic [23:0] rgb_in,
	input  logic        de_in,
	input  logic        hs_in,        // active high
	input  logic        vs_in,        // active high
	input  logic        audio_ce,     // one pulse per audio sample (AUDIO_RATE)
	input  logic [15:0] audio_l,
	input  logic [15:0] audio_r,
	input  logic        dvi_mode,     // 1 = plain DVI, no data islands
	output logic [9:0]  tmds0,        // blue
	output logic [9:0]  tmds1,        // green
	output logic [9:0]  tmds2         // red
);

// ------------------------------------------------------------ look-ahead
// PCENext: active lines are not all the same length (859/860 clocks, see
// video_480p.v), so the video preamble can't be placed by the learned line
// length.  The picture goes through a 12-clock delay instead, and the
// preamble and guard band come from the undelayed DE: exact for any line.
// (Data islands are placed by cx; in blanking lines cx is re-anchored on
// the hsync's leading edge, so a blanking line of another length moves
// nothing after it: SNESNext 0.16.)
localparam LA = 12;
logic [26:0] dl [0:LA-1];
always_ff @(posedge clk) begin
	dl[0] <= {rgb_in, de_in, hs_in, vs_in};
	for (int i = 1; i < LA; i++) dl[i] <= dl[i-1];
end
logic [23:0] rgb;
logic        de, hs, vs;
assign {rgb, de, hs, vs} = dl[LA-1];
// DE n clocks ahead of the delayed DE is dl[LA-1-n]
wire de_ahead2  = dl[LA-1-2][2];
wire de_ahead10 = dl[LA-1-10][2];

// ------------------------------------------------------------ learn timing
// cx counts pixels in the line with cx = 0 on the first active pixel; cy
// counts lines with cy = 0 on the first active line of the frame.
logic [10:0] cx = 0, since_rise = 0, line_len = 11'd908, act_w = 11'd754, de_cnt = 0;
logic [9:0]  cy = 0, act_h = 10'd574, frame_h = 10'd625, act_lines = 0;
logic        de_d = 0, cur_has_de = 0, prev_has_de = 0, lens_valid = 0;
logic [10:0] last_rise = 0;
// hsync re-anchor (SNESNext 0.16): on picture lines, where the hsync's leading
// edge falls in cx (hs_cx); on a blanking line, the edge says where that
// line really ends, and cx ends it there (not at once: at 720p the hsync
// is inside a data island, which must run on unbroken).  Until 0.15 cx ran
// on in blanking lines by line_len alone, so one blanking line of another
// length moved every data island after it until the next picture line
// (SNESNext's short line at 720p pushed them 14 clocks into the next
// picture line's video preamble and guard band).
logic        hs_q = 0, hs_lead = 0, hs_seek = 0, hs_known = 0;
logic [10:0] hs_cx = 0;
logic        ovr = 0;                 // this line ends at ovr_end, not line_len - 1
logic [10:0] ovr_end = 0;

wire de_rise  = de & ~de_d;
wire line_end = ovr ? (cx == ovr_end) : (cx == line_len - 1'd1);

always_ff @(posedge clk) begin
	de_d <= de;
	since_rise <= de_rise ? 11'd1 : (since_rise == 11'h7FF ? since_rise : since_rise + 1'd1);

	// horizontal
	if (de_rise) cx <= 11'd1;
	else if (line_end) cx <= 0;
	else cx <= cx + 1'd1;

	// hsync re-anchor
	hs_q <= hs;
	if (~de & de_d) hs_seek <= 1;
	if (line_end || de_rise) ovr <= 0;
	if (hs != hs_q) begin
		if (hs_seek && cur_has_de) begin
			// the first hsync change after a picture line's DE: its leading edge
			hs_lead <= hs; hs_cx <= cx; hs_known <= 1; hs_seek <= 0;
		end
		else if (hs_known && !cur_has_de && hs == hs_lead && !de_rise && cx != hs_cx &&
		         cx + 11'd64 > hs_cx && hs_cx + 11'd64 > cx) begin
			// a blanking line off by less than 64: it ends line_len - 1 - hs_cx
			// clocks from now, where cx would have been line_len - 1
			ovr <= 1; ovr_end <= cx + line_len - 11'd1 - hs_cx;
		end
	end

	if (de) de_cnt <= de_cnt + 1'd1;
	if (~de & de_d) begin
		if (de_cnt > 11'd300) act_w <= de_cnt;
		de_cnt <= 0;
	end

	// line bookkeeping at the end of each line
	if (line_end && !de_rise) begin
		cy <= cy + 1'd1;
		prev_has_de <= cur_has_de;
		cur_has_de  <= 0;
	end

	if (de_rise) begin : rise
		// if no line end was seen since the last active line started (line
		// shorter than line_len), that line is the previous one
		logic had_prev;
		had_prev = cur_has_de | prev_has_de;
		// the line length: the time from one line's start to the next, when
		// two in a row agree (to a clock or two: picture lines may differ by
		// one).  Not tied to the line counter below, which itself runs on
		// line_len: a wrong value left from a mode change (less than half a
		// line) used to stay for good, with the data islands misplaced.
		if (since_rise > 11'd400 && since_rise < 11'd2000 &&
		    since_rise + 11'd2 >= last_rise && last_rise + 11'd2 >= since_rise) begin
			line_len <= since_rise; lens_valid <= 1;
		end
		last_rise <= since_rise;
		if (!had_prev) begin
			// first active line of the frame
			if (cy > 10'd200 && cy < 10'd1000) frame_h <= cy;
			if (act_lines > 10'd100) act_h <= act_lines;
			act_lines <= 10'd1;
			cy <= 0;
		end
		else begin
			act_lines <= act_lines + 1'd1;
			if (cur_has_de) cy <= cy + 1'd1;
		end
		if (cur_has_de) prev_has_de <= 1;
		cur_has_de <= 1;
	end
end

// Packets alongside the video: blanking minus guards/preambles, in 32-clock packets
logic [10:0] hblank;
logic [4:0]  num_packets;
always_comb begin
	hblank = line_len - act_w;
	if (hblank < 11'd62) num_packets = 0;
	else if (((hblank - 11'd30) >> 5) > 11'd18) num_packets = 5'd18;
	else num_packets = 5'((hblank - 11'd30) >> 5);
end

// ------------------------------------------------------------ periods (as hdmi.sv)
logic [23:0] rgb_d1, video_data = 0;
logic        hs_d1, vs_d1;
logic        video_data_period = 0;
logic        video_guard = 0, video_preamble = 0;
logic        di_guard = 0, di_preamble = 0, di_period = 0;
logic        next_line_active;

assign next_line_active = (cy == frame_h - 1'd1) || (cy < act_h - 1'd1);

wire di_period_inst = num_packets > 0 && cx >= act_w + 11'd14 && cx < act_w + 11'd14 + {num_packets, 5'd0};
wire packet_enable  = di_period_inst && 5'(cx - act_w - 11'd14) == 5'd0;

always_ff @(posedge clk) begin
	rgb_d1 <= rgb;
	hs_d1  <= hs;
	vs_d1  <= vs;
	video_data_period <= de;
	video_guard    <= de_ahead2 & ~de;
	video_preamble <= de_ahead10 & ~de_ahead2;
	di_guard    <= num_packets > 0 && ((cx >= act_w + 11'd12 && cx < act_w + 11'd14) ||
	               (cx >= act_w + 11'd14 + {num_packets, 5'd0} && cx < act_w + 11'd16 + {num_packets, 5'd0}));
	di_preamble <= num_packets > 0 && cx >= act_w + 11'd4 && cx < act_w + 11'd12;
	di_period   <= di_period_inst;
end

wire video_field_end = (cx == act_w - 1'd1) && (cy == act_h - 1'd1);

// ------------------------------------------------------------ packets
logic [23:0] header;
logic [55:0] sub [3:0];
logic [4:0]  packet_pixel_counter;
logic [8:0]  packet_data;
logic [15:0] audio_word [1:0];
assign audio_word[0] = audio_l;
assign audio_word[1] = audio_r;

packet_picker #(
	.VIDEO_ID_CODE(VIC),
	.VIDEO_RATE(VIDEO_RATE),
	.VIDEO_RATE_HZ(VIDEO_RATE_HZ),
	.IT_CONTENT(1'b1),
	.AUDIO_RATE(AUDIO_RATE),
	.AUDIO_BIT_WIDTH(16),
	.VENDOR_NAME({"RetroPL", 8'd0}),
	.PRODUCT_DESCRIPTION({"AmigaNext", 56'd0}),
	.SOURCE_DEVICE_INFORMATION(8'h08)    // PC general
) packet_picker (
	.clk_pixel(clk), .audio_ce(audio_ce), .reset(reset), .vic(vic),
	.video_field_end(video_field_end), .packet_enable(packet_enable),
	.packet_pixel_counter(packet_pixel_counter), .audio_sample_word(audio_word),
	.header(header), .sub(sub)
);

packet_assembler packet_assembler (
	.clk_pixel(clk), .reset(reset), .data_island_period(di_period),
	.header(header), .sub(sub), .packet_data(packet_data), .counter(packet_pixel_counter)
);

// ------------------------------------------------------------ channel modes
logic [2:0]  mode = 3'd0;
logic [5:0]  control_data = 0;
logic [11:0] data_island_data = 0;

always_ff @(posedge clk) begin
	video_data <= rgb_d1;
	if (dvi_mode) begin
		mode <= video_data_period ? 3'd1 : 3'd0;
		control_data <= {4'b0000, vs_d1, hs_d1};
	end
	else begin
		mode <= di_guard ? 3'd4 : di_period ? 3'd3 : video_guard ? 3'd2 : video_data_period ? 3'd1 : 3'd0;
		control_data <= {{1'b0, di_preamble}, {1'b0, video_preamble || di_preamble}, {vs_d1, hs_d1}};
	end
	data_island_data[11:4] <= packet_data[8:1];
	data_island_data[3]    <= 1'b1;
	data_island_data[2]    <= packet_data[0];
	data_island_data[1:0]  <= {vs_d1, hs_d1};
end

logic [9:0] tmds [2:0];
assign tmds0 = tmds[0];
assign tmds1 = tmds[1];
assign tmds2 = tmds[2];

genvar i;
generate
	for (i = 0; i < 3; i++) begin : ch
		// channel order: 0 = blue, 1 = green, 2 = red
		tmds_channel #(.CN(i)) tmds_channel (
			.clk_pixel(clk),
			.video_data(video_data[i*8+7:i*8]),
			.data_island_data(data_island_data[i*4+3:i*4]),
			.control_data(control_data[i*2+1:i*2]),
			.mode(mode),
			.tmds(tmds[i])
		);
	end
endgenerate

endmodule
