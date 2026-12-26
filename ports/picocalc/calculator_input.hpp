#ifndef MK61_PICOCALC_CALCULATOR_INPUT_HPP
#define MK61_PICOCALC_CALCULATOR_INPUT_HPP
#include "rust_types.h"

namespace picocalc {
class Calculator;

// The physical QWERTY keyboard has an editor of its own. Calculator::input
// remains the matrix-level API used by scripts, the terminal and USB Screen.
class CalculatorInput {
public:
    bool input(u8 code, Calculator& calculator, bool commands);
    bool finish(Calculator& calculator);
    void cancel();
    const char* number() const { return number_; }
    const char* command() const { return command_; }
    bool pending() const { return number_[0] || command_[0] || operation_ != NONE; }
    bool error() const { return error_; }
    void hint(bool russian, bool commands, char out[80]) const;
private:
    static constexpr u8 NONE=0xFF, REGISTER=0xFE;
    char number_[20]{};
    char command_[16]{};
    u8 operation_=NONE;
    char address_[3]{};
    bool error_=false;
    bool programming_=false;
    bool commands_=false;
    bool prefix_=false;

    bool number_key(u8 code);
    bool emit(Calculator&, const u8* keys, unsigned count);
    bool execute(Calculator&, u8 opcode);
    bool operand(Calculator&, u8 code);
    bool prefix(Calculator&, u8 code);
    bool token(Calculator&, u8 code);
    void clear_command();
};
}
#endif
