import { VideoViewport } from '../components/VideoViewport';

// Uses the production viewport with a static frame; no native codec is involved.
@Component
export struct TestFrame {
  build() {
    Stack({ alignContent: Alignment.Center }) {
      Row() {
        Text('LEFT').fontColor(Color.White)
        Blank()
        Text('RIGHT').fontColor(Color.White)
      }
      .width('100%').padding(8)
      Circle().width('20%').aspectRatio(1).fill('#38BDF8')
      Text('16:9').fontSize(20).fontColor(Color.White)
    }
    .width('100%').height('100%')
    .backgroundColor('#164E63')
    .border({ width: 4, color: '#F59E0B' })
  }
}

@Preview({ title: '手机竖屏 · 完整画面', width: 360, height: 800 })
@Component
struct PortraitFitPreview {
  build() {
    Stack() {
      VideoViewport({ contentAspect: 16 / 9, fill: false }) { TestFrame() }
    }
    .width('100%').height('100%')
  }
}

@Preview({ title: '手机横屏 · 完整画面', width: 800, height: 360 })
@Component
struct LandscapeFitPreview {
  build() {
    Stack() {
      VideoViewport({ contentAspect: 16 / 9, fill: false }) { TestFrame() }
    }
    .width('100%').height('100%')
  }
}

@Preview({ title: '手机横屏 · 铺满裁剪', width: 800, height: 360 })
@Component
struct LandscapeFillPreview {
  build() {
    Stack() {
      VideoViewport({ contentAspect: 16 / 9, fill: true }) { TestFrame() }
    }
    .width('100%').height('100%')
  }
}
