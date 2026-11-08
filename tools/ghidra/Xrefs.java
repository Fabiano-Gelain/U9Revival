// Headless: lists references to the given addresses (function, from address, instruction) into <outFile>.
// Args: <outFile> <hexAddr>...
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.Instruction;
import ghidra.program.model.symbol.Reference;
import java.io.PrintWriter;

public class Xrefs extends GhidraScript {
  @Override
  public void run() throws Exception {
    String[] args = getScriptArgs();
    try (PrintWriter out = new PrintWriter(args[0], "UTF-8")) {
      for (int i = 1; i < args.length; i++) {
        Address a = toAddr(Long.decode(args[i]));
        out.println("== " + a);
        for (Reference r : getReferencesTo(a)) {
          Address from = r.getFromAddress();
          Function f = getFunctionContaining(from);
          Instruction ins = getInstructionAt(from);
          out.println(from + "\t" + (f == null ? "-" : f.getName() + "@" + f.getEntryPoint()) + "\t"
              + r.getReferenceType() + "\t" + (ins == null ? "" : ins.toString()));
        }
      }
    }
  }
}
