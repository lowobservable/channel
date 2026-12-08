// Copyright (c) 2025, Andrew Kay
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

module axis_source_bfm #(
    parameter DATA_WIDTH = 32
) (
    input wire aclk,

    output reg [DATA_WIDTH-1:0] m_axi_tdata,
    output reg m_axi_tvalid,
    input wire m_axi_tready
);
    initial
    begin
        m_axi_tvalid <= 0;
    end

    task send (
        input [DATA_WIDTH-1:0] data
    );
    begin
        @(posedge aclk);

        m_axi_tdata <= data;
        m_axi_tvalid <= 1;

        @(posedge aclk);

        while (m_axi_tvalid)
        begin
            if (m_axi_tready)
            begin
                m_axi_tvalid <= 0;
            end

            @(posedge aclk);
        end
    end
    endtask
endmodule
