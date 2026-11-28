// args: out addr... -> for each address, the nearest symbol at or below it (and the offset), e.g. which vtable a slot is in.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.symbol.Symbol;
import java.io.PrintWriter;

public class NearSym extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter out = new PrintWriter(args[0], "UTF-8");
        for (int i = 1; i < args.length; i++) {
            Address a = toAddr(args[i]);
            Address p = a;
            Symbol found = null;
            for (int k = 0; k < 0x4000 && found == null; k++) {
                Symbol s = getSymbolAt(p);
                if (s != null && !s.getName().startsWith("PTR_") && !s.getName().startsWith("DAT_")) found = s;
                else p = p.subtract(8);
            }
            if (found == null) out.println(args[i] + ": no symbol within 0x20000");
            else out.println(args[i] + ": " + found.getName(true) + " @ " + found.getAddress() + " +0x" + Long.toHexString(a.subtract(found.getAddress())));
        }
        out.close();
    }
}
