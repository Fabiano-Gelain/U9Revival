// Headless: decompiles the functions containing the given addresses into <outFile>.
// Args: <outFile> <hexAddr>...
import ghidra.app.decompiler.DecompInterface;
import ghidra.app.decompiler.DecompileResults;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import java.io.PrintWriter;

public class Decompile extends GhidraScript {
  @Override
  public void run() throws Exception {
    String[] args = getScriptArgs();
    DecompInterface ifc = new DecompInterface();
    ifc.openProgram(currentProgram);
    try (PrintWriter out = new PrintWriter(args[0], "UTF-8")) {
      for (int i = 1; i < args.length; i++) {
        // Long.decode accepts "0x..." and decimal (PowerShell turns unquoted 0x literals into decimal).
        Function f = getFunctionContaining(toAddr(Long.decode(args[i])));
        if (f == null) { out.println("// no function at " + args[i]); continue; }
        DecompileResults r = ifc.decompileFunction(f, 120, monitor);
        out.println("// ---- " + f.getName() + " @ " + f.getEntryPoint());
        out.println(r.decompileCompleted() ? r.getDecompiledFunction().getC() : "// failed: " + r.getErrorMessage());
      }
    }
    ifc.dispose();
  }
}
