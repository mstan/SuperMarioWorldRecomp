"""Selection data for existing renderer fixtures using the visible Mods API."""
import json
from pathlib import Path
import shutil
import tomllib


def shared_env(env):
    env=dict(env)
    aspect=env.pop('SMW_RENDER_ASPECT',None);spawn=env.pop('SMW_ENEMY_SPAWN',None)
    if aspect is None and spawn is None:return env
    root=env.get('SMW_RENDER_DIAGNOSTICS')
    if not root:raise ValueError('Renderer fixtures must use an isolated diagnostics directory')
    catalog=Path(root)/'mods/preloaded'
    if not catalog.exists():shutil.copytree(Path(__file__).resolve().parents[1]/'mods/preloaded',catalog)
    path=catalog/'state.toml';text=path.read_text(encoding='utf-8') if path.exists() else 'format_version=1\n'
    package='super-mario-world.enhancement.widescreen'
    value={'Fit':'adaptive','fit':'adaptive','adaptive':'adaptive','16:9':'16_9','21:9':'21_9','32:9':'32_9','4:3':'4_3','4_3':'4_3'}.get(aspect or 'Fit')
    if value is None:raise ValueError('Use a supported Widescreen choice or turn it off for 4:3')
    for feature in tomllib.loads(text).get('feature',[]):
        if feature.get('package_id')==package and feature.get('id')=='widescreen':
            selected=feature.get('values',{})
            if feature.get('enabled')==(value!='4_3') and (value=='4_3' or (selected.get('mode')==value and selected.get('spawn')==(spawn or 'adaptive'))):return env
            raise ValueError('Fixture already selects different Widescreen settings')
    text+='\n[[feature]]\npackage_id='+json.dumps(package)+'\nid="widescreen"\nenabled='+('false' if value=='4_3' else 'true')+'\n'
    if value!='4_3':text+='[feature.values]\nmode='+json.dumps(value)+'\nspawn='+json.dumps(spawn or 'adaptive')+'\n'
    path.write_text(text,encoding='utf-8')
    return env
