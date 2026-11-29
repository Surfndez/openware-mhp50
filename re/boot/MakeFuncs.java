// Post-analysis: create functions at PUSH {..,lr} prologues (0xB5xx / 0xE92D 0x4xxx) left undiscovered in the bootloader code.
// Arg: end address (hex) of the code area to scan from 0x08000118.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.listing.*;

public class MakeFuncs extends GhidraScript {
    public void run() throws Exception {
        long end = Long.parseLong(getScriptArgs()[0], 16);
        Memory mem = currentProgram.getMemory();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        int made = 0;
        for (int pass = 0; pass < 3; pass++) {
            for (long off = 0x08000118L; off < end; off += 2) {
                Address a = sp.getAddress(off);
                int hw = mem.getShort(a) & 0xffff;
                int hw2 = mem.getShort(a.add(2)) & 0xffff;
                boolean push16 = (hw & 0xff00) == 0xb500;
                boolean push32 = hw == 0xe92d && (hw2 & 0x4000) != 0;
                if (!push16 && !push32) continue;
                if (getFunctionContaining(a) != null) continue;
                Instruction prev = currentProgram.getListing().getInstructionContaining(a);
                if (prev != null && !prev.getAddress().equals(a)) continue;
                Data dd = getDataContaining(a);
                if (dd != null && dd.isDefined()) continue;
                disassemble(a);
                Function f = createFunction(a, null);
                if (f != null) { made++; println(String.format("made %08x", off)); }
            }
            analyzeChanges(currentProgram);
        }
        println("made " + made);
    }
}
