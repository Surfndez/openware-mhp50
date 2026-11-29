// Apply names and simple prototypes. args: names.tsv
// line: ADDR<TAB>NAME[<TAB>RET<TAB>ARG,ARG,...]   types: void int uint short ushort char uchar float double ptr
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.data.*;
import java.io.*;
import java.util.*;

public class MHPNames extends GhidraScript {
    DataType t(String s) {
        switch (s.trim()) {
            case "void": return VoidDataType.dataType;
            case "int": return IntegerDataType.dataType;
            case "uint": return UnsignedIntegerDataType.dataType;
            case "short": return ShortDataType.dataType;
            case "ushort": return UnsignedShortDataType.dataType;
            case "char": return CharDataType.dataType;
            case "uchar": return UnsignedCharDataType.dataType;
            case "float": return FloatDataType.dataType;
            case "double": return DoubleDataType.dataType;
            case "u64": return UnsignedLongLongDataType.dataType;
            case "f32": return UnsignedIntegerDataType.dataType;
            case "ptr": return PointerDataType.dataType;
        }
        return IntegerDataType.dataType;
    }
    public void run() throws Exception {
        AddressSpace sp = currentProgram.getAddressFactory().getDefaultAddressSpace();
        BufferedReader br = new BufferedReader(new FileReader(getScriptArgs()[0]));
        String line; int n = 0, p = 0;
        while ((line = br.readLine()) != null) {
            if (line.trim().isEmpty() || line.startsWith("#")) continue;
            String[] f = line.split("\t");
            Address a = sp.getAddress(Long.parseLong(f[0].trim(), 16));
            Function fn = getFunctionAt(a);
            if (fn == null) { disassemble(a); fn = createFunction(a, f[1].trim()); }
            if (fn == null) { println("no function at " + a); continue; }
            fn.setName(f[1].trim(), SourceType.USER_DEFINED); n++;
            if (f.length >= 3 && !f[2].trim().isEmpty()) {
                List<ParameterImpl> ps = new ArrayList<>();
                if (f.length >= 4 && !f[3].trim().isEmpty()) {
                    int i = 0;
                    for (String s : f[3].split(",")) ps.add(new ParameterImpl("p" + (i++), t(s), currentProgram));
                }
                ReturnParameterImpl rp = new ReturnParameterImpl(t(f[2]), currentProgram);
                fn.updateFunction(currentProgram.getCompilerSpec().getDefaultCallingConvention().getName(), rp, ps, Function.FunctionUpdateType.DYNAMIC_STORAGE_ALL_PARAMS, true, SourceType.USER_DEFINED);
                p++;
            }
        }
        println("renamed " + n + ", prototypes " + p);
    }
}
