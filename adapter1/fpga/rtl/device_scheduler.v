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

module device_scheduler (
    input wire clk,
    input wire reset,

    // Requests in...
    input wire [7:0] in_tdata,
    input wire in_tvalid,
    output reg in_tready,

    // Schedule out...
    output reg [7:0] out_tdata,
    output reg out_tvalid,
    input wire out_tready
);
    reg [255:0] request;

    wire [7:0] address;
    wire address_valid;

    device_arbiter arbiter (
        .request(request),

        .address(address),
        .address_valid(address_valid)
    );

    always @(posedge clk)
    begin
        in_tready <= 1;

        // Clear request first to allow it to be rescheduled in the same clock cycle.
        if (out_tready && out_tvalid)
        begin
            request[out_tdata] <= 0;
            out_tvalid <= 0;
        end

        if (!out_tvalid && address_valid)
        begin
            out_tdata <= address;
            out_tvalid <= 1;
        end

        if (in_tvalid)
        begin
            request[in_tdata] <= 1;
        end

        if (reset)
        begin
            request <= 256'b0;

            in_tready <= 0;
            out_tvalid <= 0;
        end
    end
endmodule
