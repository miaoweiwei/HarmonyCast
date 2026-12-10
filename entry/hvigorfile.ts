import type { HvigorPlugin } from '@ohos/hvigor';
import { hapTasks, OhosPluginId, type OhosHapContext } from '@ohos/hvigor-ohos-plugin';
import { readFileSync } from 'fs';
import { join } from 'path';

const checkReleaseArkVersion: HvigorPlugin = {
  pluginId: 'flowcast-check-release-ark-version',
  apply(node) {
    node.afterNodeEvaluate(() => {
      const context = node.getContext(OhosPluginId.OHOS_HAP_PLUGIN) as OhosHapContext;
      if (context.getBuildMode() !== 'release') return;

      context.targets(target => {
        const name = target.getTargetName();
        node.registerTask({
          name: `${name}@CheckReleaseArkVersion`,
          dependencies: [`${name}@GeneratePkgModuleJson`],
          postDependencies: [`${name}@PackageHap`],
          run() {
            const file = join(target.getModulePathDetails().getIntermediatesRes(), 'module.json');
            const version = JSON.parse(readFileSync(file, 'utf8')).module?.virtualMachine;
            if (typeof version !== 'string' || !/^ark\d+(?:\.\d+){3}$/.test(version)) {
              throw new Error(`Invalid module.virtualMachine in ${file}: ${JSON.stringify(version)}. ` +
                'Check that Hvigor can start the SDK Node process for ts2abc.js, then perform a clean release build.');
            }
          }
        });
      });
    });
  }
};

export default {
  system: hapTasks,
  plugins: [checkReleaseArkVersion]
};
