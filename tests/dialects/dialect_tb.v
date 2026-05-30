// Testbench used to exercise VCD writer dialects across simulators.
// Generates a deterministic short waveform that covers scope hierarchy,
// scalar/vector/wide signals, real values, and an x/z transition window.
//
// Regenerate vendored fixtures by running this file under the target
// simulator (Verilator binary mode or Icarus iverilog+vvp). See the
// build commands in tests/dialects/README or the project changelog.
`timescale 1ns/1ps

module inner;
    reg [31:0] counter = 32'h0000_0000;
    reg [63:0] wide    = 64'hCAFEBABE_DEADBEEF;
    real       analog  = 0.0;

    initial begin
        #1  counter = 32'hAABBCCDD; analog = 1.5;
        #1  counter = 32'h12345678; analog = -0.25;
        #2  counter = 32'h00000005; analog = 3.14;
        #5  wide    = 64'h0123456789ABCDEF;
    end
endmodule

module dialect_tb;
    reg clk = 1'b0;
    reg rst = 1'b1;

    /* verilator lint_off UNUSED */
    reg [3:0] state = 4'h0;
    reg [3:0] flag  = 4'bxxxx;  // exercise x at t=0
    /* verilator lint_on UNUSED */

    inner u_inner();

    initial begin
        $dumpfile("dialect.vcd");
        $dumpvars(0, dialect_tb);

        #2  rst = 1'b0;
        #2  state = 4'h1;
        #2  state = 4'h2; flag = 4'hA;
        #2  state = 4'h3;
        #2  state = 4'h5; flag = 4'bzzzz;  // z transition
        #2  state = 4'h7;
        #2  state = 4'hF;
        #4  $finish;
    end

    always #1 clk = ~clk;
endmodule
