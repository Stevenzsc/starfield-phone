// args: out text... -> every occurrence of the bytes of each text (substring match), the start of the string containing
// it (scanning back to a 0 byte) and the code referencing that start.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.symbol.Reference;
import java.io.PrintWriter;

public class StrFind extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(args[0], "UTF-8");
        Memory mem = currentProgram.getMemory();
        for (int i = 1; i < args.length; i++) {
            byte[] s = args[i].getBytes("US-ASCII");
            out.println("==== \"" + args[i] + "\"");
            Address a = mem.getMinAddress();
            int hits = 0;
            while (hits < 40) {
                a = mem.findBytes(a, s, null, true, monitor);
                if (a == null) break;
                Address st = a;
                for (int k = 0; k < 256; k++) {
                    Address p = st.subtract(1);
                    if (mem.getByte(p) == 0) break;
                    st = p;
                }
                StringBuilder txt = new StringBuilder();
                for (Address p = st; txt.length() < 120; p = p.add(1)) {
                    byte b = mem.getByte(p);
                    if (b == 0) break;
                    txt.append(b >= 32 && b < 127 ? (char) b : '.');
                }
                out.println("  " + a + " in string @ " + st + ": " + txt);
                for (Reference r : getReferencesTo(st)) {
                    out.println("    from " + r.getFromAddress() + " in " + getFunctionContaining(r.getFromAddress()));
                }
                hits++;
                a = a.add(1);
            }
        }
        out.close();
    }
}
