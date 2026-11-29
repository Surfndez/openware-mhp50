// Apply function names from a TSV (addr<TAB>name<TAB>comment) to the current program.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import java.io.*;

public class MHP50Names extends GhidraScript {
    public void run() throws Exception {
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        BufferedReader br = new BufferedReader(new FileReader(getScriptArgs()[0]));
        String line; int n = 0;
        while ((line = br.readLine()) != null) {
            line = line.trim(); if (line.isEmpty() || line.startsWith("#")) continue;
            String[] f = line.split("\t");
            Address a = sp.getAddress(Long.parseLong(f[0], 16));
            Function fn = getFunctionAt(a);
            if (fn == null) { disassemble(a); fn = createFunction(a, f[1]); }
            if (fn != null) { fn.setName(f[1], SourceType.USER_DEFINED); if (f.length > 2) fn.setComment(f[2]); n++; }
            else println("no function at " + a);
        }
        println("renamed " + n);
    }
}
