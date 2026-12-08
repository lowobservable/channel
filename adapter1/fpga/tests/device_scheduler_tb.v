`default_nettype none

`include "assert.v"

module device_scheduler_tb;
    reg clk = 0;

    reg scheduler_reset = 1;

    device_scheduler scheduler (
        .clk(clk),
        .reset(scheduler_reset),

        .in_tdata(source.m_axi_tdata),
        .in_tvalid(source.m_axi_tvalid),

        .out_tready(sink.s_axi_tready)
    );

    axis_source_bfm #(
        .DATA_WIDTH(8)
    ) source (
        .aclk(clk),

        .m_axi_tready(scheduler.in_tready)
    );

    axis_sink_bfm #(
        .DATA_WIDTH(8)
    ) sink (
        .aclk(clk),

        .s_axi_tdata(scheduler.out_tdata),
        .s_axi_tvalid(scheduler.out_tvalid)
    );

    initial
    begin
        forever
        begin
            #1 clk = ~clk;
        end
    end

    initial
    begin
        $dumpfile("device_scheduler_tb.vcd");
        $dumpvars(0, device_scheduler_tb);

        test_schedule;

        #10;

        $finish;
    end

    task test_schedule;
        reg [7:0] out;
    begin
        $display("START: test_schedule");

        reset;

        source.send(8'h12);
        source.send(8'h34);

        sink.recv(out);

        `assert_equal(out, 8'h12, "first device scheduled should be 12");

        sink.recv(out);

        `assert_equal(out, 8'h34, "second device scheduled should be 34");

        `assert_low(scheduler.out_tvalid, "no device should be scheduled");

        $display("END: test_schedule");
    end
    endtask

    task reset;
    begin
        scheduler_reset <= 1;

        @(posedge clk);

        scheduler_reset <= 0;

        @(posedge clk);
    end
    endtask
endmodule
