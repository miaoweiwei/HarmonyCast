import libentry from 'libentry.so';

@Component
export struct DirectMediaVideo {
  @Prop @Watch("commandChanged") command: libentry.DirectVideoCommand;
  @Prop muted: boolean = false;
  @Prop fill: boolean = false;
  private controller: VideoController = new VideoController();
  private playerId: number = 0;
  private active: boolean = false;
  private ready: boolean = false;
  private duration: number = 0;
  private positionSeconds: number = 0;
  private playingRate: number = 0;
  private appliedRate: number = -1;
  private appliedSeek: number = -1;

  aboutToAppear(): void {
    this.playerId = this.command.id;
    this.active = true;
  }
  aboutToDisappear(): void { this.active = false; }

  private report(): void {
    libentry.reportMediaVideo(this.playerId, this.positionSeconds, this.duration, this.playingRate, this.ready);
  }

  private prepared(duration: number): void {
    if (!this.active || this.ready || !Number.isFinite(duration) || duration < 0) return;
    this.duration = duration;
    this.ready = true;
    this.report();
    this.commandChanged();
  }

  private commandChanged(): void {
    if (!this.active || !this.ready || this.command.id !== this.playerId) return;
    if (this.appliedSeek !== this.command.seekRevision) {
      this.appliedSeek = this.command.seekRevision;
      const initial = this.appliedSeek === 0;
      const seconds = initial ? this.command.startFraction * this.duration : this.command.seekSeconds;
      if (!initial || seconds > 0) {
        this.controller.setCurrentTime(this.duration > 0 ? Math.min(seconds, this.duration) : seconds);
      }
    }
    if (this.command.rate !== this.appliedRate) {
      this.appliedRate = this.command.rate;
      if (this.appliedRate === 0) this.controller.pause();
      else this.controller.start();
    }
  }

  private playing(value: boolean): void {
    if (!this.active || !this.ready) return;
    this.playingRate = value ? 1 : 0;
    this.report();
  }

  private updated(seconds: number): void {
    if (!this.active || !this.ready || !Number.isFinite(seconds) || seconds < 0) return;
    this.positionSeconds = seconds;
    this.report();
  }

  private finished(): void {
    if (!this.active) return;
    this.active = false;
    libentry.finishMediaVideo(this.playerId);
  }

  build() {
    Video({ src: this.command.url, controller: this.controller })
      .width('100%')
      .height('100%')
      .autoPlay(false)
      .controls(false)
      .muted(this.muted)
      .objectFit(this.fill ? ImageFit.Cover : ImageFit.Contain)
      .onPrepared((event) => { if (event) this.prepared(event.duration); })
      .onStart(() => this.playing(true))
      .onPause(() => this.playing(false))
      .onUpdate((event) => { if (event) this.updated(event.time); })
      .onSeeked((event) => { if (event) this.updated(event.time); })
      .onFinish(() => this.finished())
      .onError(() => this.finished())
  }
}
