// Copyright (c) 2023, Andrew Kay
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

module axi_mm_channel_out #(
    parameter CLOCKS_PER_100_NS = 5 // 50 MHz clock period is 20 ns
) (
    input wire aclk,
    input wire aresetn,

    output reg irq,

    // AXI4-Lite control interface...
    input wire [15:0] s_axi_araddr,
    input wire s_axi_arvalid,
    output reg s_axi_arready,

    output reg [31:0] s_axi_rdata,
    output reg [1:0] s_axi_rresp,
    output reg s_axi_rvalid,
    input wire s_axi_rready,

    input wire [15:0] s_axi_awaddr,
    input wire s_axi_awvalid,
    output reg s_axi_awready,

    input wire [31:0] s_axi_wdata,
    input wire [3:0] s_axi_wstrb,
    input wire s_axi_wvalid,
    output reg s_axi_wready,

    output reg [1:0] s_axi_bresp,
    output reg s_axi_bvalid,
    input wire s_axi_bready,

    // AXI4-Lite storage interface...
    output wire [31:0] m_axi_araddr,
    output wire m_axi_arvalid,
    input wire m_axi_arready,

    input wire [63:0] m_axi_rdata,
    input wire [1:0] m_axi_rresp,
    input wire m_axi_rvalid,
    output wire m_axi_rready,

    output wire [31:0] m_axi_awaddr,
    output wire m_axi_awvalid,
    input wire m_axi_awready,

    output wire [63:0] m_axi_wdata,
    output wire [7:0] m_axi_wstrb,
    output wire m_axi_wvalid,
    input wire m_axi_wready,

    input wire [1:0] m_axi_bresp,
    input wire m_axi_bvalid,
    output wire m_axi_bready,

    // Parallel Channel "A"...
    input wire [7:0] a_bus_in,
    input wire a_bus_in_parity,
    output wire [7:0] a_bus_out,
    output wire a_bus_out_parity,

    output wire a_operational_out,
    input wire a_request_in,
    output wire a_hold_out,
    output wire a_select_out,
    input wire a_select_in,
    output wire a_address_out,
    input wire a_operational_in,
    input wire a_address_in,
    output wire a_command_out,
    input wire a_status_in,
    input wire a_service_in,
    output wire a_service_out,
    output wire a_suppress_out,

    output reg frontend_enable,

    output reg wrap_tester_enable,
    output reg [19:0] wrap_tester_driver,
    input wire [19:0] wrap_tester_receiver,

    output wire indicator_operational,
    output wire indicator_connected,
    output wire indicator_error,

    output wire debug_0,
    output wire debug_1
);
    reg channel_enable = 0;
    reg [7:0] channel_state;
    wire [15:0] channel_error;

    reg [255:0] start_pending;
    reg [255:0] status_pending;

    reg [7:0] control_device_address;
    reg [7:0] channel_device_address;

    // TODO: Once halt and reset are implemented, additional specific clear
    // registers may be required but I'm not certain. It may only require one
    // for each state machine:
    //
    // - clear_control_pending - clears start etc. pending, set by channel
    // - clear_channel_pending - clears status pending, set by control
    reg clear_start_pending;
    reg clear_status_pending;

    wire device_interrupt;
    wire [7:0] device_interrupt_address;

    device_arbiter device_interrupt_arbiter (
        .request(status_pending),

        .address(device_interrupt_address),
        .address_valid(device_interrupt)
    );

    always @(posedge aclk)
    begin
        irq <= device_interrupt;

        if (!aresetn)
        begin
            irq <= 0;
        end
    end

    // The device tables are shared between the control interface and channel
    // state machines.
    //
    // The first table contains fields that can be written to by both control
    // interface and channel state machines, the control interface can only
    // update these when there is no operation pending or in-flight.
    localparam TABLE_1_STORAGE_ADDRESS_OFFSET = 0;
    localparam TABLE_1_COUNT_OFFSET = 32;
    localparam TABLE_1_COMMAND_CHAINING = 49;
    localparam TABLE_1_COMMAND_CHAINED = 50;
    localparam TABLE_1_COMMAND_OFFSET = 51;
    localparam TABLE_1_DEVICE_ENABLE = 59;

    wire [59:0] table_1_control_read_data;
    reg [59:0] table_1_control_write_data;
    reg table_1_control_write;

    wire [59:0] table_1_channel_read_data;
    reg [59:0] table_1_channel_write_data;
    reg table_1_channel_write;

    (* keep_hierarchy = "yes" *)
    device_table #(
        .DATA_WIDTH(60)
    ) table_1 (
        .clk(aclk),

        .control_address(control_device_address),
        .control_read_data(table_1_control_read_data),
        .control_write_data(table_1_control_write_data),
        .control_write(table_1_control_write),

        .channel_address(channel_device_address),
        .channel_read_data(table_1_channel_read_data),
        .channel_write_data(table_1_channel_write_data),
        .channel_write(table_1_channel_write)
    );

    // The second table contains fields that are written only by the channel
    // state machine, such as status, and may be updated at any time.
    localparam TABLE_2_CONDITION_CODE_OFFSET = 0;
    localparam TABLE_2_STATUS_STACKED = 4;
    localparam TABLE_2_STATUS_OFFSET = 5;
    localparam TABLE_2_DEVICE_ACTIVE = 13;
    localparam TABLE_2_SUBCHANNEL_ACTIVE = 14;

    wire [14:0] table_2_control_read_data;

    wire [14:0] table_2_channel_read_data;
    reg [14:0] table_2_channel_write_data;
    reg table_2_channel_write;

    (* keep_hierarchy = "yes" *)
    device_table #(
        .DATA_WIDTH(15)
    ) table_2 (
        .clk(aclk),

        .control_address(control_device_address),
        .control_read_data(table_2_control_read_data),
        .control_write_data(),
        .control_write(1'b0), // Read only

        .channel_address(channel_device_address),
        .channel_read_data(table_2_channel_read_data),
        .channel_write_data(table_2_channel_write_data),
        .channel_write(table_2_channel_write)
    );

    reg channel_scheduler_in_tvalid;

    wire [7:0] channel_scheduler_out_tdata;
    wire channel_scheduler_out_tvalid;
    reg channel_scheduler_out_tready;

    device_scheduler scheduler (
        .clk(aclk),
        .reset(!aresetn),

        .in_tdata(control_device_address),
        .in_tvalid(channel_scheduler_in_tvalid),
        .in_tready(), // Always asserted outside of reset

        .out_tdata(channel_scheduler_out_tdata),
        .out_tvalid(channel_scheduler_out_tvalid),
        .out_tready(channel_scheduler_out_tready)
    );

    // The control interface...
    //
    //     ---- ---- | ---- ---- | ---- ---- | ---- ----
    // C0: AAAA AAAA | D         |           |         E <- "Channel enable"
    //               |           |           |
    // C2: DDDD DDDD | DDDD DDDD | DDDD    W |         F <- Frontend enable
    // C3: RRRR RRRR | RRRR RRRR | RRRR    ^--------------- Wrap tester enable
    //     ---- ---- | ---- ---- | ---- ---- | ---- ----
    // D0: AAAA AAAA |           |           |         E <- "Device enable"
    // D1:           | SSSS SSSS | PS     BA | CCCC    S <- Start / Start Pending
    //                             ^^     ^^--------------- Active
    //                             ++---------------------- Pending / Stacked
    // D2: NNNN NNNN | NNNN NNNN |        DG | CCCC CCCC
    //                                    ^^--------------- Command Chained / Chaining
    // D3: AAAA AAAA | AAAA AAAA | AAAA AAAA | AAAA AAAA <- Storage address
    localparam CONTROL_STATE_IDLE = 0;
    localparam CONTROL_STATE_READ = 1;
    localparam CONTROL_STATE_READ_CHANNEL = 2;
    localparam CONTROL_STATE_READ_DEVICE_1 = 3;
    localparam CONTROL_STATE_READ_DEVICE_2 = 4;
    localparam CONTROL_STATE_WRITE = 5;
    localparam CONTROL_STATE_WRITE_CHANNEL = 6;
    localparam CONTROL_STATE_WRITE_DEVICE_1 = 7;
    localparam CONTROL_STATE_WRITE_DEVICE_2 = 8;
    localparam CONTROL_STATE_WRITE_DEVICE_3 = 9;

    reg [3:0] control_state;
    reg control_last_write;
    reg control_ownership;

    reg [15:0] raddr;
    reg raddr_loaded;
    reg [15:0] waddr;
    reg waddr_loaded;
    reg [31:0] wdata;
    // verilator lint_off UNUSEDSIGNAL
    reg [3:0] wstrb;
    // verilator lint_on UNUSEDSIGNAL
    reg wdata_loaded;

    always @(posedge aclk)
    begin
        s_axi_arready <= 0;
        s_axi_awready <= 0;
        s_axi_wready <= 0;

        table_1_control_write <= 0;
        channel_scheduler_in_tvalid <= 0;

        clear_status_pending <= 0;

        if (clear_start_pending)
        begin
            start_pending[channel_device_address] <= 0;
        end

        case (control_state)
            CONTROL_STATE_IDLE:
            begin
                // NOTE: Without a buffer, we cannot accept a read or write with
                // a response pending.
                s_axi_arready <= !raddr_loaded && !s_axi_rvalid;

                if (s_axi_arvalid && s_axi_arready)
                begin
                    s_axi_arready <= 0;

                    raddr <= s_axi_araddr;
                    raddr_loaded <= 1;
                end

                s_axi_awready <= !waddr_loaded && !s_axi_bvalid;

                if (s_axi_awvalid && s_axi_awready)
                begin
                    s_axi_awready <= 0;

                    waddr <= s_axi_awaddr;
                    waddr_loaded <= 1;
                end

                s_axi_wready <= !wdata_loaded && !s_axi_bvalid;

                if (s_axi_wvalid && s_axi_wready)
                begin
                    s_axi_wready <= 0;

                    wdata <= s_axi_wdata;
                    wstrb <= s_axi_wstrb;
                    wdata_loaded <= 1;
                end

                if (waddr_loaded && wdata_loaded && (!raddr_loaded || !control_last_write))
                begin
                    control_state <= CONTROL_STATE_WRITE;
                end
                else if (raddr_loaded)
                begin
                    control_state <= CONTROL_STATE_READ;
                end

                if (s_axi_rvalid && s_axi_rready)
                begin
                    s_axi_rvalid <= 0;
                    s_axi_arready <= 1;
                end

                if (s_axi_bvalid && s_axi_bready)
                begin
                    s_axi_bvalid <= 0;
                    s_axi_awready <= 1;
                    s_axi_wready <= 1;
                end
            end

            CONTROL_STATE_READ:
            begin
                control_device_address <= raddr[11:4];
                raddr_loaded <= 0;
                control_last_write <= 0;

                if (raddr[15:4] == 12'b0)
                begin
                    control_state <= CONTROL_STATE_READ_CHANNEL;
                end
                else if (raddr[15:12] == 4'b1)
                begin
                    control_state <= CONTROL_STATE_READ_DEVICE_1;
                end
                else
                begin
                    s_axi_rresp <= 2'b10; // SLVERR
                    s_axi_rvalid <= 1;

                    control_state <= CONTROL_STATE_IDLE;
                end
            end

            CONTROL_STATE_READ_CHANNEL:
            begin
                s_axi_rresp <= 2'b00;

                case (raddr[3:0])
                    4'h0:
                    begin
                        s_axi_rdata <= { device_interrupt_address, device_interrupt, 22'b0, channel_enable };
                    end

                    4'h4: // TODO: Temporary debug register
                    begin
                        s_axi_rdata <= { channel_state, channel_error, 8'b0 };
                    end

                    4'h8:
                    begin
                        s_axi_rdata <= { wrap_tester_driver, 3'b0, wrap_tester_enable, 7'b0, frontend_enable };
                    end

                    4'hc:
                    begin
                        s_axi_rdata <= { wrap_tester_receiver, 12'b0 };
                    end

                    default:
                    begin
                        s_axi_rresp <= 2'b10; // SLVERR
                    end
                endcase

                s_axi_rvalid <= 1;

                control_state <= CONTROL_STATE_IDLE;
            end

            CONTROL_STATE_READ_DEVICE_1:
            begin
                // Delay for BRAM read.
                control_state <= CONTROL_STATE_READ_DEVICE_2;
            end

            CONTROL_STATE_READ_DEVICE_2:
            begin
                s_axi_rresp <= 2'b00;

                case (raddr[3:0])
                    4'h0:
                    begin
                        s_axi_rdata <= { control_device_address, 23'b0, table_1_control_read_data[TABLE_1_DEVICE_ENABLE] };
                    end

                    4'h4:
                    begin
                        s_axi_rdata <= { 8'b0, table_2_control_read_data[TABLE_2_STATUS_OFFSET+:8], status_pending[control_device_address], table_2_control_read_data[TABLE_2_STATUS_STACKED], 4'b0, table_2_control_read_data[TABLE_2_SUBCHANNEL_ACTIVE], table_2_control_read_data[TABLE_2_DEVICE_ACTIVE], table_2_control_read_data[TABLE_2_CONDITION_CODE_OFFSET+:4], 3'b0, start_pending[control_device_address] };
                    end

                    4'h8:
                    begin
                        s_axi_rdata <= { table_1_control_read_data[TABLE_1_COUNT_OFFSET+:16], 6'b0, table_1_control_read_data[TABLE_1_COMMAND_CHAINED], table_1_control_read_data[TABLE_1_COMMAND_CHAINING], table_1_control_read_data[TABLE_1_COMMAND_OFFSET+:8] };
                    end

                    4'hc:
                    begin
                        s_axi_rdata <= table_1_control_read_data[TABLE_1_STORAGE_ADDRESS_OFFSET+:32];
                    end

                    default:
                    begin
                        s_axi_rresp <= 2'b10; // SLVERR
                    end
                endcase

                s_axi_rvalid <= 1;

                control_state <= CONTROL_STATE_IDLE;
            end

            CONTROL_STATE_WRITE:
            begin
                control_device_address <= waddr[11:4];
                waddr_loaded <= 0;
                wdata_loaded <= 0;
                control_last_write <= 1;

                s_axi_bresp <= 2'b00;

                if (waddr[15:4] == 12'b0)
                begin
                    control_state <= CONTROL_STATE_WRITE_CHANNEL;
                end
                else if (waddr[15:12] == 4'b1)
                begin
                    control_state <= CONTROL_STATE_WRITE_DEVICE_1;
                end
                else
                begin
                    s_axi_bresp <= 2'b10; // SLVERR
                    s_axi_bvalid <= 1;

                    control_state <= CONTROL_STATE_IDLE;
                end
            end

            CONTROL_STATE_WRITE_CHANNEL:
            begin
                s_axi_bresp <= 2'b00;

                case (waddr[3:0])
                    4'h0:
                    begin
                        // TODO: wstrb
                        channel_enable <= wdata[0];
                    end

                    4'h8:
                    begin
                        // TODO: wstrb
                        frontend_enable <= wdata[0];

                        // NOTE: Enabling the wrap test while the channel is
                        // enabled is probably undesirable, but not enforced.
                        wrap_tester_enable <= wdata[8];
                        wrap_tester_driver <= wdata[31:12];
                    end

                    default:
                    begin
                        s_axi_bresp <= 2'b10; // SLVERR
                    end
                endcase

                s_axi_bvalid <= 1;

                control_state <= CONTROL_STATE_IDLE;
            end

            CONTROL_STATE_WRITE_DEVICE_1:
            begin
                // Delay for BRAM read.
                control_state <= CONTROL_STATE_WRITE_DEVICE_2;
            end

            CONTROL_STATE_WRITE_DEVICE_2:
            begin
                // TODO: This requires some more thought, for now I think it is
                // safe to assume this block owns the shared RAM only if there
                // is no start pending and the device is not active. Once
                // a start is pending or while the device is active the channel
                // owns the shared RAM.
                //
                // It is safe, I hope, to check here BEFORE proceeding to the
                // next state, only this block can move a device into a pending
                // state and pending can only be reset AFTER the device is
                // marked active.
                control_ownership <= !start_pending[control_device_address] && !table_2_control_read_data[TABLE_2_DEVICE_ACTIVE];

                // Copy the current state so we can patch it easily in the next
                // state, the write will only be performed if we have ownership.
                table_1_control_write_data <= table_1_control_read_data;

                control_state <= CONTROL_STATE_WRITE_DEVICE_3;
            end

            CONTROL_STATE_WRITE_DEVICE_3:
            begin
                s_axi_bresp <= 2'b00;

                case (waddr[3:0])
                    4'h0:
                    begin
                        if (control_ownership)
                        begin
                            // TODO: wstrb
                            table_1_control_write_data[TABLE_1_DEVICE_ENABLE] <= wdata[0];
                            table_1_control_write <= 1;

                            // If enabling a device with stacked status then
                            // schedule the device so the status can be
                            // unstacked and made pending.
                            if (wdata[0] && table_2_control_read_data[TABLE_2_STATUS_STACKED])
                            begin
                                channel_scheduler_in_tvalid <= 1;
                            end
                        end
                    end

                    4'h4:
                    begin
                        // TODO: Don't allow a start operation if the channel is
                        // not enabled... not absolutely necessary here as the
                        // channel state machine performs validation and the
                        // caller should do the same.

                        // TODO: wstrb
                        if (wdata[0])
                        begin
                            start_pending[control_device_address] <= 1;

                            channel_scheduler_in_tvalid <= 1;
                        end

                        if (wdata[15])
                        begin
                            clear_status_pending <= 1;

                            // Schedule so stacked status can be unstacked and
                            // made pending, we could do this only if status is
                            // stacked but that seems unecessary.
                            channel_scheduler_in_tvalid <= 1;
                        end
                    end

                    4'h8:
                    begin
                        if (control_ownership)
                        begin
                            // TODO: wstrb
                            table_1_control_write_data[TABLE_1_COMMAND_OFFSET+:8] <= wdata[7:0];
                            table_1_control_write_data[TABLE_1_COMMAND_CHAINING] <= wdata[8];
                            table_1_control_write_data[TABLE_1_COMMAND_CHAINED] <= wdata[9];
                            table_1_control_write_data[TABLE_1_COUNT_OFFSET+:16] <= wdata[31:16];
                            table_1_control_write <= 1;
                        end
                    end

                    4'hc:
                    begin
                        if (control_ownership)
                        begin
                            // TODO: wstrb
                            table_1_control_write_data[TABLE_1_STORAGE_ADDRESS_OFFSET+:32] <= wdata;
                            table_1_control_write <= 1;
                        end
                    end

                    default:
                    begin
                        s_axi_bresp <= 2'b10; // SLVERR
                    end
                endcase

                s_axi_bvalid <= 1;

                control_state <= CONTROL_STATE_IDLE;
            end
        endcase

        if (!aresetn)
        begin
            s_axi_arready <= 0;
            s_axi_rvalid <= 0;
            s_axi_awready <= 0;
            s_axi_wready <= 0;
            s_axi_bvalid <= 0;

            raddr_loaded <= 0;
            waddr_loaded <= 0;
            wdata_loaded <= 0;

            channel_scheduler_in_tvalid <= 0;

            channel_enable <= 0;
            frontend_enable <= 0;
            wrap_tester_enable <= 0;

            start_pending <= 256'b0;

            control_state <= CONTROL_STATE_IDLE;
        end
    end

    // The channel side of things...
    localparam CHANNEL_STATE_IDLE = 0;
    localparam CHANNEL_STATE_SCHEDULE_1 = 1;
    localparam CHANNEL_STATE_REQUEST_1 = 2;
    localparam CHANNEL_STATE_REQUEST_2 = 3;
    localparam CHANNEL_STATE_LOAD_1 = 4;
    localparam CHANNEL_STATE_LOAD_2 = 5;
    localparam CHANNEL_STATE_SCHEDULE_2 = 6;
    localparam CHANNEL_STATE_START_1 = 7;
    localparam CHANNEL_STATE_START_2 = 8;
    localparam CHANNEL_STATE_START_3 = 9;
    localparam CHANNEL_STATE_START_4 = 10;
    localparam CHANNEL_STATE_START_5 = 11;
    localparam CHANNEL_STATE_START_6 = 12;
    localparam CHANNEL_STATE_START_7 = 13;
    localparam CHANNEL_STATE_CONNECTED = 14;
    localparam CHANNEL_STATE_WAIT = 15;
    localparam CHANNEL_STATE_STORE_1 = 16;
    localparam CHANNEL_STATE_STORE_2 = 17;
    localparam CHANNEL_STATE_STORE_3 = 18;
    localparam CHANNEL_STATE_ACCEPT_STATUS_1 = 19;
    localparam CHANNEL_STATE_STACK_STATUS_1 = 20;
    localparam CHANNEL_STATE_SEND_DATA_1 = 21;
    localparam CHANNEL_STATE_SEND_DATA_2 = 22;
    localparam CHANNEL_STATE_SEND_DATA_3 = 23;
    localparam CHANNEL_STATE_RECEIVE_DATA_1 = 24;
    localparam CHANNEL_STATE_RECEIVE_DATA_2 = 25;
    localparam CHANNEL_STATE_RECEIVE_DATA_3 = 26;
    localparam CHANNEL_STATE_STOP = 27;
    localparam CHANNEL_STATE_TEST_IO_1 = 28;
    localparam CHANNEL_STATE_TEST_IO_2 = 29;

    localparam CHANNEL_STATE_TODO = 30;

    reg scheduled;
    wire device_enable = table_1_channel_read_data[TABLE_1_DEVICE_ENABLE];
    reg subchannel_active;
    reg device_active;
    reg [7:0] status;
    reg status_pending_queued;
    reg status_stacked;
    wire [7:0] command = table_1_channel_read_data[TABLE_1_COMMAND_OFFSET+:8];
    wire command_chained = table_1_channel_read_data[TABLE_1_COMMAND_CHAINED];
    wire command_chaining = table_1_channel_read_data[TABLE_1_COMMAND_CHAINING];
    reg [15:0] count;
    reg [31:0] storage_address;
    reg increment;
    reg [3:0] condition_code;

    reg [23:0] channel_in_tdata;
    reg channel_in_tvalid;
    wire channel_in_tready;

    wire [23:0] channel_out_tdata;
    wire channel_out_tvalid;
    reg channel_out_tready;

    wire [1:0] channel_data_direction = { 1'b1, command[0] };
    reg channel_suppress_status = 1;
    reg channel_burst;
    wire channel_connected;
    wire channel_request;

    channel_out_protocol #(
        .CLOCKS_PER_100_NS(CLOCKS_PER_100_NS)
    ) protocol (
        .clk(aclk),
        .reset(!channel_enable),

        .in_tdata(channel_in_tdata),
        .in_tvalid(channel_in_tvalid),
        .in_tready(channel_in_tready),

        .out_tdata(channel_out_tdata),
        .out_tvalid(channel_out_tvalid),
        .out_tready(channel_out_tready),

        .data_direction(channel_data_direction),
        .suppress_status(channel_suppress_status),
        .burst(channel_burst),
        .connected(channel_connected),
        .request(channel_request),
        .error(channel_error),

        .a_bus_in(a_bus_in),
        .a_bus_in_parity(a_bus_in_parity),
        .a_bus_out(a_bus_out),
        .a_bus_out_parity(a_bus_out_parity),
        .a_operational_out(a_operational_out),
        .a_request_in(a_request_in),
        .a_hold_out(a_hold_out),
        .a_select_out(a_select_out),
        .a_select_in(a_select_in),
        .a_address_out(a_address_out),
        .a_operational_in(a_operational_in),
        .a_address_in(a_address_in),
        .a_command_out(a_command_out),
        .a_status_in(a_status_in),
        .a_service_in(a_service_in),
        .a_service_out(a_service_out),
        .a_suppress_out(a_suppress_out)
    );

    reg storage_write;
    wire [7:0] storage_data_read;
    reg [7:0] storage_data_write;
    reg storage_start = 0;
    wire storage_done;

    always @(posedge aclk)
    begin
        table_1_channel_write <= 0;
        table_2_channel_write <= 0;
        channel_scheduler_out_tready <= 0;
        channel_in_tvalid <= 0;
        channel_out_tready <= 0;

        clear_start_pending <= 0;

        if (clear_status_pending)
        begin
            status_pending[control_device_address] <= 0;
        end

        increment <= 0;

        if (increment)
        begin
            count <= count - 1;
            storage_address <= storage_address + 1;
        end

        if (channel_error[0])
        begin
            // Something is going wrong...
        end
        else
        if (!channel_enable)
        begin
            channel_state <= CHANNEL_STATE_IDLE;
        end
        else
        begin
            case (channel_state)
                CHANNEL_STATE_IDLE:
                begin
                    channel_burst <= 0;

                    if (channel_scheduler_out_tvalid)
                    begin
                        scheduled <= 1;

                        channel_state <= CHANNEL_STATE_SCHEDULE_1;
                    end
                    else if (channel_request)
                    begin
                        scheduled <= 0;

                        channel_state <= CHANNEL_STATE_REQUEST_1;
                    end
                end

                CHANNEL_STATE_SCHEDULE_1:
                begin
                    channel_scheduler_out_tready <= 1;

                    if (channel_scheduler_out_tready && channel_scheduler_out_tvalid)
                    begin
                        channel_scheduler_out_tready <= 0;

                        channel_device_address <= channel_scheduler_out_tdata;

                        channel_state <= CHANNEL_STATE_LOAD_1;
                    end
                end

                CHANNEL_STATE_REQUEST_1:
                begin
                    channel_in_tdata <= 24'h010000; // XXX - Select Requestor
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_REQUEST_2;
                    end
                end

                CHANNEL_STATE_REQUEST_2:
                begin
                    channel_out_tready <= 1;

                    if (channel_out_tready && channel_out_tvalid)
                    begin
                        channel_out_tready <= 0;

                        if (channel_out_tdata[23:16] == 8'h00) // XXX - Ack
                        begin
                            channel_device_address <= channel_out_tdata[15:8];

                            channel_state <= CHANNEL_STATE_LOAD_1;
                        end
                        else if (channel_out_tdata[23:16] == 8'hff) // XXX - Error
                        begin
                            // Address not operational error here means that no
                            // device intercepted the 'select in', 'request in'
                            // likely got deasserted while we were attempting to
                            // select the requestor.
                            if (channel_out_tdata[15:8] == 8'h02)
                            begin
                                channel_state <= CHANNEL_STATE_IDLE;
                            end
                            else
                            begin
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                        end
                    end
                end

                CHANNEL_STATE_LOAD_1:
                begin
                    // Delay for BRAM read, likely overkill but we can't
                    // consider the RAM contents valid until one cycle after
                    // we've seen the start pending trigger in the previous
                    // state.
                    channel_state <= CHANNEL_STATE_LOAD_2;
                end

                CHANNEL_STATE_LOAD_2:
                begin
                    subchannel_active <= table_2_channel_read_data[TABLE_2_SUBCHANNEL_ACTIVE];
                    device_active <= table_2_channel_read_data[TABLE_2_DEVICE_ACTIVE];
                    status_stacked <= table_2_channel_read_data[TABLE_2_STATUS_STACKED];
                    count <= table_1_channel_read_data[TABLE_1_COUNT_OFFSET+:16];
                    storage_address <= table_1_channel_read_data[TABLE_1_STORAGE_ADDRESS_OFFSET+:32];

                    // Copy the current state so we can patch it easily in
                    // later states.
                    table_1_channel_write_data <= table_1_channel_read_data;
                    table_2_channel_write_data <= table_2_channel_read_data;

                    channel_state <= scheduled ? CHANNEL_STATE_SCHEDULE_2 : CHANNEL_STATE_CONNECTED;
                end

                CHANNEL_STATE_SCHEDULE_2: // XXX - "Schedule Dispatch"
                begin
                    if (device_enable && status_stacked && !status_pending[channel_device_address])
                    begin
                        // Unstack status with test I/O.
                        channel_state <= CHANNEL_STATE_TEST_IO_1;
                    end
                    else if (start_pending[channel_device_address])
                    begin
                        channel_state <= CHANNEL_STATE_START_1;
                    end
                    else
                    begin
                        channel_state <= CHANNEL_STATE_IDLE;
                    end
                end

                CHANNEL_STATE_START_1:
                begin
                    channel_burst <= 1;

                    if (command[3:0] == 4'h0 || command[3:0] == 4'h8)
                    begin
                        // Test I/O and other reserved commands are reserved for
                        // use by the channel subsystem.
                        condition_code <= 4'h5; // XXX - Reserved Command

                        channel_state <= CHANNEL_STATE_START_5;
                    end
                    else if (!device_enable)
                    begin
                        condition_code <= 4'h1; // XXX - Device Disabled

                        channel_state <= CHANNEL_STATE_START_5;
                    end
                    else if (device_active)
                    begin
                        // NOTE: This is probably not necessary, the initial
                        // selection should indicate busy in these cases.
                        condition_code <= 4'h4; // XXX - Device Busy

                        channel_state <= CHANNEL_STATE_START_5;
                    end
                    else if (status_pending[channel_device_address])
                    begin
                        // NOTE: We only need to consider status pending here,
                        // the scheduler gives priority to unstacking stacked
                        // status prior to starting a command.
                        condition_code <= 4'h3; // XXX - Status Pending

                        channel_state <= CHANNEL_STATE_START_5;
                    end
                    else
                    begin
                        channel_state <= CHANNEL_STATE_START_2;
                    end
                end

                CHANNEL_STATE_START_2:
                begin
                    channel_in_tdata <= { 3'b0, command_chained, 4'h2, channel_device_address, command }; // XXX - Initial Selection
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_START_3;
                    end
                end

                CHANNEL_STATE_START_3:
                begin
                    channel_out_tready <= 1;

                    if (channel_out_tready && channel_out_tvalid)
                    begin
                        channel_out_tready <= 0;

                        if (channel_out_tdata[19:16] == 4'h1) // XXX - Status
                        begin
                            if (!channel_out_tdata[20])
                            begin
                                // Invalid parity...
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                            else if (channel_out_tdata[15:8] == channel_device_address && channel_out_tdata[23])
                            begin
                                // Defer handling of initial status.
                                status <= channel_out_tdata[7:0];

                                channel_state <= CHANNEL_STATE_START_4;
                            end
                        end
                        else if (channel_out_tdata[23:16] == 8'hff) // XXX - Error
                        begin
                            if (channel_out_tdata[15:8] == 8'h02)
                            begin
                                condition_code <= 4'h2; // XXX - Device Not Operational

                                channel_state <= CHANNEL_STATE_START_5;
                            end
                            else
                            begin
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                        end
                    end
                end

                CHANNEL_STATE_START_4:
                begin
                    condition_code <= 4'h0; // XXX - Started

                    if (status[4]) // Busy
                    begin
                        condition_code <= 4'h4; // XXX - Device Busy

                        channel_state <= CHANNEL_STATE_START_5;
                    end
                    else if (status == 8'h00) // Accepted
                    begin
                        subchannel_active <= 1;
                        device_active <= 1;

                        channel_state <= CHANNEL_STATE_START_5; // was connected
                    end
                    else if (status == 8'h08) // Channel End
                    begin
                        // Immediate command that no longer requires the channel,
                        // but is not device end.
                        device_active <= 1;
                        status_pending_queued <= 1;

                        channel_state <= CHANNEL_STATE_START_5; // was idle
                    end
                    else
                    begin
                        status_pending_queued <= 1;

                        channel_state <= CHANNEL_STATE_START_5; // was idle
                    end
                end

                CHANNEL_STATE_START_5:
                begin
                    table_2_channel_write_data[TABLE_2_SUBCHANNEL_ACTIVE] <= subchannel_active;
                    table_2_channel_write_data[TABLE_2_DEVICE_ACTIVE] <= device_active;
                    table_2_channel_write_data[TABLE_2_STATUS_OFFSET+:8] <= status;
                    table_2_channel_write_data[TABLE_2_CONDITION_CODE_OFFSET+:4] <= condition_code;
                    table_2_channel_write <= 1;

                    channel_state <= CHANNEL_STATE_START_6;
                end

                CHANNEL_STATE_START_6:
                begin
                    // Delay for BRAM write.
                    channel_state <= CHANNEL_STATE_START_7;
                end

                CHANNEL_STATE_START_7:
                begin
                    // It is important that we write the device active to RAM
                    // before we clear the start pending to ensure we retain
                    // ownership of the shared RAM.
                    clear_start_pending <= 1;

                    // It is also important that we don't signal status pending
                    // until the RAM has been written.
                    status_pending_queued <= 0;

                    if (status_pending_queued)
                    begin
                        status_pending[channel_device_address] <= 1;
                    end

                    // It seems like there should be more conditions to check
                    // here, but we cannot have started the command if the
                    // subchannel was active so we can only be subchannel active
                    // here if the command was accepted and the control unit
                    // still requires the channel (see previous state where this
                    // is set).
                    if (subchannel_active)
                    begin
                        channel_state <= CHANNEL_STATE_CONNECTED;
                    end
                    else
                    begin
                        channel_state <= CHANNEL_STATE_IDLE;
                    end
                end

                CHANNEL_STATE_CONNECTED:
                begin
                    channel_out_tready <= 1;

                    channel_burst <= subchannel_active; // TODO: Based on contention

                    // TODO: !device_enable handling here is probably a little
                    // more complex than outlined... this works for the simple
                    // case where a device is enabled or disabled outside of
                    // a channel initiated operation.

                    if (channel_out_tready && channel_out_tvalid)
                    begin
                        channel_out_tready <= 0;

                        if (channel_out_tdata[19:16] == 4'h1) // XXX - Status
                        begin
                            if (!channel_out_tdata[20])
                            begin
                                // Invalid parity...
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                            else if (device_enable && !status_pending[channel_device_address])
                            begin
                                if (subchannel_active && channel_out_tdata[3]) // Channel End
                                begin
                                    subchannel_active <= 0;
                                end

                                if (device_active && channel_out_tdata[2]) // Device End
                                begin
                                    device_active <= 0;
                                end

                                status <= channel_out_tdata[7:0];
                                status_pending_queued <= 1;
                                status_stacked <= 0;

                                channel_state <= CHANNEL_STATE_ACCEPT_STATUS_1;
                            end
                            else
                            begin
                                status_stacked <= 1;

                                channel_state <= CHANNEL_STATE_STACK_STATUS_1;
                            end
                        end
                        else if (channel_out_tdata[19:16] == 4'h2) // XXX - Service
                        begin
                            if (count == 16'b0)
                            begin
                                channel_state <= CHANNEL_STATE_STOP;
                            end
                            else if (command[0])
                            begin
                                channel_state <= CHANNEL_STATE_SEND_DATA_1;
                            end
                            else if (!channel_out_tdata[20])
                            begin
                                // Invalid parity...
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                            else
                            begin
                                storage_data_write <= channel_out_tdata[7:0];

                                channel_state <= CHANNEL_STATE_RECEIVE_DATA_1;
                            end
                        end
                        else
                        begin
                            channel_state <= CHANNEL_STATE_TODO;
                        end
                    end
                    else if (!channel_connected)
                    begin
                        channel_state <= CHANNEL_STATE_IDLE;
                    end
                end

                CHANNEL_STATE_WAIT:
                begin
                    channel_out_tready <= 1;

                    if (channel_out_tready && channel_out_tvalid)
                    begin
                        channel_out_tready <= 0;

                        channel_state <= CHANNEL_STATE_STORE_1;
                    end
                end

                CHANNEL_STATE_STORE_1:
                begin
                    table_1_channel_write_data[TABLE_1_COUNT_OFFSET+:16] <= count;
                    table_1_channel_write_data[TABLE_1_STORAGE_ADDRESS_OFFSET+:32] <= storage_address;
                    table_1_channel_write <= 1;

                    table_2_channel_write_data[TABLE_2_SUBCHANNEL_ACTIVE] <= subchannel_active;
                    table_2_channel_write_data[TABLE_2_DEVICE_ACTIVE] <= device_active;
                    table_2_channel_write_data[TABLE_2_STATUS_OFFSET+:8] <= status;
                    table_2_channel_write_data[TABLE_2_STATUS_STACKED] <= status_stacked;
                    table_2_channel_write_data[TABLE_2_CONDITION_CODE_OFFSET+:4] <= condition_code;
                    table_2_channel_write <= 1;

                    channel_state <= CHANNEL_STATE_STORE_2;
                end

                CHANNEL_STATE_STORE_2:
                begin
                    // Delay for BRAM write.
                    channel_state <= CHANNEL_STATE_STORE_3;
                end

                CHANNEL_STATE_STORE_3:
                begin
                    // It is also important that we don't signal status pending
                    // until the RAM has been written.
                    status_pending_queued <= 0;

                    if (status_pending_queued)
                    begin
                        status_pending[channel_device_address] <= 1;
                    end

                    if (channel_connected)
                    begin
                        channel_state <= CHANNEL_STATE_CONNECTED;
                    end
                    else
                    begin
                        channel_state <= CHANNEL_STATE_IDLE;
                    end
                end

                CHANNEL_STATE_ACCEPT_STATUS_1:
                begin
                    channel_in_tdata <= { 3'b0, command_chaining, 20'h30000 }; // XXX - Accept Status
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_WAIT;
                    end
                end

                CHANNEL_STATE_STACK_STATUS_1:
                begin
                    channel_in_tdata <= 24'h040000; // XXX - Stack Status
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_WAIT;
                    end
                end

                CHANNEL_STATE_SEND_DATA_1:
                begin
                    storage_write <= 0;
                    storage_start <= 1;

                    channel_state <= CHANNEL_STATE_SEND_DATA_2;
                end

                CHANNEL_STATE_SEND_DATA_2:
                begin
                    storage_start <= 0;

                    if (storage_done)
                    begin
                        channel_state <= CHANNEL_STATE_SEND_DATA_3;
                    end
                end

                CHANNEL_STATE_SEND_DATA_3:
                begin
                    channel_in_tdata <= { 8'h05, storage_data_read, 8'h00 }; // XXX - Send Data
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

increment <= 1;

                        channel_state <= CHANNEL_STATE_WAIT;
                    end
                end

                CHANNEL_STATE_RECEIVE_DATA_1:
                begin
                    storage_write <= 1;
                    storage_start <= 1;

                    channel_state <= CHANNEL_STATE_RECEIVE_DATA_2;
                end

                CHANNEL_STATE_RECEIVE_DATA_2:
                begin
                    storage_start <= 0;

                    if (storage_done)
                    begin
                        channel_state <= CHANNEL_STATE_RECEIVE_DATA_3;
                    end
                end

                CHANNEL_STATE_RECEIVE_DATA_3:
                begin
                    channel_in_tdata <= 24'h060000; // XXX - Accept Data
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

increment <= 1;

                        channel_state <= CHANNEL_STATE_WAIT;
                    end
                end

                CHANNEL_STATE_STOP:
                begin
                    channel_in_tdata <= 24'h070000; // XXX - Stop
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_WAIT;
                    end
                end

                CHANNEL_STATE_TEST_IO_1:
                begin
                    // NOTE: It is not clear to me if command chained should be
                    // indicated when executing test I/O, it may be moot if
                    // stacking status resets command chaining.
                    //
                    // SPEC: The command-chaining condition [...] is reset
                    // whenever the I/O device receives [...] stack status [...]
                    channel_in_tdata <= { 8'h02, channel_device_address, 8'h00 }; // XXX - Initial Selection
                    channel_in_tvalid <= 1;

                    if (channel_in_tready && channel_in_tvalid)
                    begin
                        channel_in_tvalid <= 0;

                        channel_state <= CHANNEL_STATE_TEST_IO_2;
                    end
                end

                CHANNEL_STATE_TEST_IO_2:
                begin
                    channel_out_tready <= 1;

                    if (channel_out_tready && channel_out_tvalid)
                    begin
                        channel_out_tready <= 0;

                        if (channel_out_tdata[19:16] == 4'h1) // XXX - Status
                        begin
                            if (!channel_out_tdata[20])
                            begin
                                // Invalid parity...
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                            else if (channel_out_tdata[15:8] == channel_device_address && channel_out_tdata[23])
                            begin
                                if (subchannel_active && channel_out_tdata[3]) // Channel End
                                begin
                                    subchannel_active <= 0;
                                end

                                if (device_active && channel_out_tdata[2]) // Device End
                                begin
                                    device_active <= 0;
                                end

                                status <= channel_out_tdata[7:0];
                                status_pending_queued <= 1;
                                status_stacked <= 0;

                                channel_state <= CHANNEL_STATE_STORE_1;
                            end
                        end
                        else if (channel_out_tdata[23:16] == 8'hff) // XXX - Error
                        begin
                            if (channel_out_tdata[15:8] == 8'h02) // XXX - Device Not Operational
                            begin
                                channel_state <= CHANNEL_STATE_IDLE;
                            end
                            else
                            begin
                                channel_state <= CHANNEL_STATE_TODO;
                            end
                        end
                    end
                end

                CHANNEL_STATE_TODO:
                begin
                    $display("TODO");
                    $finish;
                end
            endcase
        end

        if (!aresetn)
        begin
            status_pending <= 256'h0;
            status_pending_queued <= 0;

            channel_state <= CHANNEL_STATE_IDLE;
        end
    end

    axi_byte_io storage (
        .aclk(aclk),
        .aresetn(aresetn),

        .busy(),
        .addr(storage_address),
        .write(storage_write),
        .data_read(storage_data_read),
        .data_write(storage_data_write),
        .start(storage_start),
        .done(storage_done),

        .m_axi_araddr(m_axi_araddr),
        .m_axi_arvalid(m_axi_arvalid),
        .m_axi_arready(m_axi_arready),
        .m_axi_rdata(m_axi_rdata),
        .m_axi_rresp(m_axi_rresp),
        .m_axi_rvalid(m_axi_rvalid),
        .m_axi_rready(m_axi_rready),
        .m_axi_awaddr(m_axi_awaddr),
        .m_axi_awvalid(m_axi_awvalid),
        .m_axi_awready(m_axi_awready),
        .m_axi_wdata(m_axi_wdata),
        .m_axi_wstrb(m_axi_wstrb),
        .m_axi_wvalid(m_axi_wvalid),
        .m_axi_wready(m_axi_wready),
        .m_axi_bresp(m_axi_bresp),
        .m_axi_bvalid(m_axi_bvalid),
        .m_axi_bready(m_axi_bready)
    );

    assign indicator_operational = channel_enable;
    assign indicator_connected = channel_connected;
    assign indicator_error = channel_error[0];

    assign debug_0 = 0;
    assign debug_1 = 0;
endmodule
