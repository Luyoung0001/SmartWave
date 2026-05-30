`timescale 1ns/1ps

module testbench;
    localparam int BUS_WIDTH = 8192;

    logic clk = 1'b0;
    logic rst_n = 1'b0;
    /* verilator lint_off UNUSEDSIGNAL */
    logic valid = 1'b0;
    logic ready = 1'b0;
    /* verilator lint_on UNUSEDSIGNAL */
    logic [31:0] cycle = 32'd0;
    logic [31:0] state = 32'h1234_5678;

    logic [BUS_WIDTH-1:0] payload0 = {BUS_WIDTH{1'b0}};
    logic [BUS_WIDTH-1:0] payload1 = {BUS_WIDTH{1'b1}};
    logic [BUS_WIDTH-1:0] payload2 = {BUS_WIDTH/2{2'b01}};
    logic [BUS_WIDTH-1:0] payload3 = {BUS_WIDTH/2{2'b10}};
    logic [BUS_WIDTH-1:0] payload4 = {BUS_WIDTH/4{4'h3}};
    logic [BUS_WIDTH-1:0] payload5 = {BUS_WIDTH/4{4'hc}};
    logic [BUS_WIDTH-1:0] payload6 = {BUS_WIDTH/8{8'ha5}};
    logic [BUS_WIDTH-1:0] payload7 = {BUS_WIDTH/8{8'h5a}};

    int unsigned cycles = 1024;
    string dump_path = "tests/generated/testbench.vcd";

    initial begin
        void'($value$plusargs("cycles=%d", cycles));
        void'($value$plusargs("dump=%s", dump_path));

        $dumpfile(dump_path);
        $dumpvars(0, testbench);

        repeat (5) begin
            #1 clk = ~clk;
        end
        rst_n = 1'b1;

        repeat (cycles * 2) begin
            #1 clk = ~clk;
        end

        #1 $finish;
    end

    always_ff @(posedge clk) begin
        if (!rst_n) begin
            valid <= 1'b0;
            ready <= 1'b0;
            cycle <= 32'd0;
            state <= 32'h1234_5678;
        end else begin
            valid <= cycle[1];
            ready <= ~cycle[2];
            cycle <= cycle + 32'd1;
            state <= {state[30:0], state[31] ^ state[21] ^ state[1] ^ state[0]};

            payload0 <= ~payload0;
            payload1 <= {payload1[BUS_WIDTH-2:0], payload1[BUS_WIDTH-1]};
            payload2 <= payload2 ^ {BUS_WIDTH{cycle[0]}};
            payload3 <= {payload3[BUS_WIDTH-33:0], payload3[BUS_WIDTH-1:BUS_WIDTH-32]};
            payload4 <= payload4 + {{(BUS_WIDTH-32){1'b0}}, state};
            payload5 <= payload5 - {{(BUS_WIDTH-32){1'b0}}, cycle};
            payload6 <= {payload6[0], payload6[BUS_WIDTH-1:1]};
            payload7 <= payload7 ^ {BUS_WIDTH/32{cycle}};
        end
    end
endmodule
