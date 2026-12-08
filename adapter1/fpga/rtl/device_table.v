// Copyright (c) 2026, Andrew Kay
//
// Permission to use, copy, modify, and/or distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

`default_nettype none

module device_table #(
    parameter DATA_WIDTH = 8
) (
    input wire clk,

    input wire [7:0] control_address,
    output reg [DATA_WIDTH-1:0] control_read_data,
    input wire [DATA_WIDTH-1:0] control_write_data,
    input wire control_write,

    input wire [7:0] channel_address,
    output reg [DATA_WIDTH-1:0] channel_read_data,
    input wire [DATA_WIDTH-1:0] channel_write_data,
    input wire channel_write
);
    (* ram_style = "block" *)
    reg [DATA_WIDTH-1:0] ram [0:255];

    integer i;

    initial
    begin
        for (i = 0; i < 256; i = i + 1)
        begin
            ram[i] = { DATA_WIDTH{1'b0} };
        end
    end

    always @(posedge clk)
    begin
        control_read_data <= ram[control_address];

        if (control_write)
        begin
            ram[control_address] <= control_write_data;
        end
    end

    always @(posedge clk)
    begin
        channel_read_data <= ram[channel_address];

        if (channel_write)
        begin
            ram[channel_address] <= channel_write_data;
        end
    end
endmodule
