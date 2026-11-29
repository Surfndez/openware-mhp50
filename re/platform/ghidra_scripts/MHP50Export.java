import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.address.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import java.io.*;
import java.util.*;

public class MHP50Export extends GhidraScript {
    public void run() throws Exception {
        String outdir = getScriptArgs()[0];
        Listing lst = currentProgram.getListing();
        ReferenceManager rm = currentProgram.getReferenceManager();
        SymbolTable st = currentProgram.getSymbolTable();
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        // functions
        PrintWriter pf = new PrintWriter(new FileWriter(outdir + "/functions.tsv"));
        FunctionIterator fi = lst.getFunctions(true);
        List<Function> funcs = new ArrayList<>();
        while (fi.hasNext()) funcs.add(fi.next());
        for (Function f : funcs) {
            int ncallers = f.getCallingFunctions(monitor).size();
            StringBuilder sb = new StringBuilder();
            for (Function c : f.getCalledFunctions(monitor)) sb.append(c.getEntryPoint()).append(' ');
            pf.println(f.getEntryPoint() + "\t" + f.getName() + "\t" + f.getBody().getNumAddresses() + "\t" + ncallers + "\t" + sb);
        }
        pf.close();
        // SFR / PPB xrefs
        PrintWriter px = new PrintWriter(new FileWriter(outdir + "/sfr_xrefs.tsv"));
        MemoryBlock[] blocks = {currentProgram.getMemory().getBlock("APB1"), currentProgram.getMemory().getBlock("APB2"), currentProgram.getMemory().getBlock("AHB"), currentProgram.getMemory().getBlock("PPB_SCS"), currentProgram.getMemory().getBlock("BOOTLOADER"), currentProgram.getMemory().getBlock("USBFS"), currentProgram.getMemory().getBlock("PERIPH_BB"), currentProgram.getMemory().getBlock("SYSFLASH"), currentProgram.getMemory().getBlock("VENDOR_OB"), currentProgram.getMemory().getBlock("FLASH_GAP"), currentProgram.getMemory().getBlock("FLASH_TAIL"), currentProgram.getMemory().getBlock("UI"), currentProgram.getMemory().getBlock("DBGMCU")};
        for (MemoryBlock b : blocks) {
            if (b == null) continue;
            AddressIterator ai = rm.getReferenceDestinationIterator(new AddressSet(b.getStart(), b.getEnd()), true);
            while (ai.hasNext()) {
                Address to = ai.next();
                Symbol s = st.getPrimarySymbol(to);
                for (Reference r : rm.getReferencesTo(to)) {
                    Address from = r.getFromAddress();
                    Function f = getFunctionContaining(from);
                    Instruction ins = lst.getInstructionAt(from);
                    px.println(to + "\t" + (s==null?"":s.getName()) + "\t" + from + "\t" + (f==null?"-":f.getName()+"@"+f.getEntryPoint()) + "\t" + r.getReferenceType() + "\t" + (ins==null?"":ins.toString()));
                }
            }
        }
        px.close();
        // decompile
        DecompInterface di = new DecompInterface();
        DecompileOptions opt = new DecompileOptions();
        di.setOptions(opt);
        di.toggleCCode(true); di.toggleSyntaxTree(true);
        di.openProgram(currentProgram);
        PrintWriter pd = new PrintWriter(new FileWriter(outdir + "/decomp.c"));
        for (Function f : funcs) {
            if (monitor.isCancelled()) break;
            DecompileResults res = di.decompileFunction(f, 60, monitor);
            pd.println("// ===== " + f.getEntryPoint() + " " + f.getName() + " size=" + f.getBody().getNumAddresses());
            if (res != null && res.decompileCompleted()) pd.println(res.getDecompiledFunction().getC());
            else pd.println("// decompile failed: " + (res==null?"null":res.getErrorMessage()));
        }
        pd.close();
        di.dispose();
        println("exported " + funcs.size() + " functions");
    }
}
