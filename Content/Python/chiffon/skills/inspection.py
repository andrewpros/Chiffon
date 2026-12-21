import unreal
from toolset_registry.agent_skill import agent_skill


@agent_skill
class ChiffonInspection(unreal.AgentSkill):
    """Chiffon の初期姿勢と風だけで、不要な押し出し、めり込み、素体との交差、過伸長や揺れ残りをカードごとに検査する。"""

    instructions = """
## 準備

chiffon.tools.ChiffonTools の get_state で対象デフォーマーとクック済み LOD を確認する。
同じメッシュに素体があれば肌のマテリアルスロット名を調べ、衣服を含めず body_slots に渡す。
別の素体メッシュを設定済みなら空配列で使える。素体が不明なら空配列にして検査範囲を明記する。
アニメーションは使わない。アセットやプレビューを変更・保存しない。

## 実行

start_inspection に deformer、body_slots、lod を渡す。通常は unit_wind=true で検査中だけ風の影響度と倍率を 1 にする。
通常は 5 m/s で水平8方向と上下を調べる。detailed=true では 5 m/s で水平8方向、10 m/s で水平8方向と上下の計18通りを調べる。
どちらも突風と反転を別に検査する。返された run_id を get_inspection で数秒ごとに確認し、必要なら cancel_inspection で中断する。
完了後は JSON、CSV と HTML の分布図を読む。

## 判定

基準姿勢 A の球・カプセル内の頂点数、固定点、素体交差面を調べる。無重力・無風の衝突なし B と衝突あり C の最終差を確認し、
単独有効・単独無効の結果で押し出しの原因を絞る。厚みによる接触と形状内部への侵入を別々に報告する。
風では重力あり無風と比較し、最悪のカード、方向、フレーム、骨、深さ、交差面、風停止後の残留を記録する。
開いた素体の法線側だけでは貫通を断定しない。初期交差の有無と新規交差を区別する。
動きや接触が足りない部位、素体未指定の検査は未確認とし、合格扱いしない。変更の提案と実行は分ける。
"""
