/** Size the SURFACE in vp; native scaling fills this correctly shaped rectangle.
 * Keep the surface mounted while rotating or changing fit mode. */
@Component
export struct VideoViewport {
  @Prop contentAspect: number = 16 / 9;
  @Prop fill: boolean = false;
  @BuilderParam content: () => void;
  @State private viewportWidth: number = 1;
  @State private viewportHeight: number = 1;

  private aspect(): number {
    return this.contentAspect > 0 && Number.isFinite(this.contentAspect) ? this.contentAspect : 16 / 9;
  }

  private videoHeight(): number {
    const heightAtFullWidth: number = this.viewportWidth / this.aspect();
    return this.fill ? Math.max(heightAtFullWidth, this.viewportHeight) :
      Math.min(heightAtFullWidth, this.viewportHeight);
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      Stack() {
        this.content()
      }
      .width(this.videoHeight() * this.aspect())
      .height(this.videoHeight())
    }
    .width('100%')
    .height('100%')
    .backgroundColor(Color.Black)
    .clip(true)
    .onAreaChange((_oldArea: Area, newArea: Area) => {
      const w: number = Number(newArea.width);
      const h: number = Number(newArea.height);
      if (w > 0 && h > 0) {
        this.viewportWidth = w;
        this.viewportHeight = h;
      }
    })
  }
}
